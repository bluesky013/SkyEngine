#include <content/assets/WorldAsset.h>
#include <core/archive/MemoryStreamArchive.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <limits>
#include <particle/ParticleEffect.h>
#include <particle/ParticleSchema.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticlePreviewEffectRegistry.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleSystem.h>
#include <particle/world/ParticleWorldConfig.h>

#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

using namespace sky;
using namespace sky::particle;

namespace {
    class ParticleWorldPersistence : public testing::Test {
    protected:
        void SetUp() override
        {
            auto       &registry = WorldSubSystemRegistry::Get();
            const auto *schema   = registry.GetPersistentSchema(Name(ParticleSystem::NAME.data()), false);
            ASSERT_NE(schema, nullptr);
            auto registration    = *schema;
            registration.factory = [](World &, const Any &config) -> std::unique_ptr<IWorldSubSystem> {
                const auto *value = config.GetAsConst<ParticleWorldConfig>();
                if (config && !value)
                    return {};
                auto system = std::make_unique<ParticleSystem>();
                if (!system->SetConfig(value ? *value : ParticleWorldConfig{}))
                    return {};
                return system;
            };
            registered = registry.Register(Name(ParticleSystem::NAME.data()), std::move(registration));
            ASSERT_TRUE(registered);
        }

        void TearDown() override
        {
            if (registered)
                WorldSubSystemRegistry::Get().Unregister(Name(ParticleSystem::NAME.data()));
        }

        std::string LegacySource(std::string_view omitted = {}) const
        {
            const std::pair<std::string_view, std::string> fields[] = {{"effect", "\"" + effectId.ToString() + "\""},
                                                                       {"autoplay", "false"},
                                                                       {"loop", "false"},
                                                                       {"visible", "false"},
                                                                       {"rateScale", "2.5"},
                                                                       {"budget", "37"}};
            std::ostringstream                             json;
            json << R"({"assetRoots":[],"subSystems":[{"name":"Particle","enabled":true}],"actors":[{"uuid":")" << actorId.ToString()
                 << R"(","name":"Legacy particles","components":[{"type":")" << TypeInfo<ParticleComponent>::RegisteredId().ToString()
                 << R"(","data":{"classId":")" << TypeInfo<ParticleComponentData>::RegisteredId().ToString() << R"(","elements":{)";
            bool first = true;
            for (const auto &[name, value] : fields) {
                if (name == omitted)
                    continue;
                if (!first)
                    json << ',';
                json << '"' << name << "\":" << value;
                first = false;
            }
            json << R"(}}}]}]})";
            return json.str();
        }

        static bool Cook(std::string_view source, WorldAssetData &output, std::string &error)
        {
            IMemoryArchive stream(source.data(), source.size());
            return CookWorldJson(stream, output, error);
        }

        static std::string Encode(const WorldAssetData &data)
        {
            OMemoryArchive      stream;
            BinaryOutputArchive archive(stream);
            data.Save(archive);
            EXPECT_TRUE(archive.IsValid());
            return {stream.Data(), stream.Size()};
        }

        const Uuid actorId    = Uuid::Create();
        const Uuid effectId   = Uuid::Create();
        bool       registered = false;
    };
} // namespace

TEST_F(ParticleWorldPersistence, LegacySourceDefaultsNewFieldsThroughWorldCookAndColdInstantiation)
{
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(LegacySource(), cooked, error)) << error;
    const auto         bytes = Encode(cooked);
    IMemoryArchive     stream(bytes.data(), bytes.size());
    BinaryInputArchive archive(stream);
    WorldAssetData     loaded;
    loaded.Load(archive);
    ASSERT_TRUE(archive.IsValid());
    ASSERT_TRUE(loaded.IsLoadValid()) << loaded.GetLoadError();
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(loaded, world, error)) << error;
    ASSERT_NE(world->GetSubSystem(Name(ParticleSystem::NAME.data())), nullptr);
    auto *const actor = world->GetActorByUuid(actorId);
    ASSERT_NE(actor, nullptr);
    const auto *component = actor->GetComponent<ParticleComponent>();
    ASSERT_NE(component, nullptr);
    ParticleComponentData expected;
    expected.effect    = effectId;
    expected.autoplay  = false;
    expected.loop      = false;
    expected.visible   = false;
    expected.rateScale = 2.5f;
    expected.budget    = 37;
    EXPECT_EQ(component->GetData(), expected);
    EXPECT_TRUE(component->GetAttachment());
}

TEST_F(ParticleWorldPersistence, MissingOriginalFieldsRejectCookAndPreserveValidOutput)
{
    WorldAssetData cooked;
    std::string    error;
    ASSERT_TRUE(Cook(LegacySource(), cooked, error)) << error;
    const auto retained = Encode(cooked);
    for (const auto *field : {"effect", "autoplay", "loop", "visible", "rateScale", "budget"}) {
        SCOPED_TRACE(field);
        EXPECT_FALSE(Cook(LegacySource(field), cooked, error));
        EXPECT_NE(error.find("Missing required World field"), std::string::npos);
        EXPECT_EQ(Encode(cooked), retained);
    }
    WorldPtr world;
    ASSERT_TRUE(InstantiateWorldAsset(cooked, world, error)) << error;
    auto *const actor = world->GetActorByUuid(actorId);
    ASSERT_NE(actor, nullptr);
    const auto *component = actor->GetComponent<ParticleComponent>();
    ASSERT_NE(component, nullptr);
    EXPECT_EQ(component->GetEffect(), effectId);
    EXPECT_EQ(component->GetBudget(), 37u);
}

TEST(ParticleWorld, InMemoryPreviewEffectDrivesSimulationWithoutACookedProduct)
{
    ParticleEffectDesc effect;
    effect.fixedBounds = {{-1.f, -1.f, -1.f}, {1.f, 1.f, 1.f}};
    ParticleEmitterDesc emitter;
    emitter.name       = Name("spark");
    emitter.capacity   = 32;
    emitter.spawn.rate = 40.f;
    emitter.bounds     = effect.fixedBounds;
    emitter.modules.push_back({ParticleModuleType::INITIALIZE, Name("Initialize"), {}});
    emitter.renderers.push_back({});
    effect.emitters.push_back(emitter);
    const auto compiled = CompileParticleEffect(effect);
    ASSERT_TRUE(compiled.succeeded);

    auto data      = std::make_shared<ParticleEffectAssetData>();
    data->programs = compiled.programs;
    data->valid    = true;

    CounterPtr<World> world(World::CreateWorld());
    ASSERT_TRUE(world);
    auto *system = new ParticleSystem();
    world->AddSubSystem(Name(ParticleSystem::NAME.data()), system);
    auto *actor = world->CreateActor();
    ASSERT_TRUE(actor);
    auto *component = actor->AddComponent<ParticleComponent>();
    ASSERT_TRUE(component);
    const Uuid effectId = Uuid::Create();
    component->SetEffect(effectId);
    ParticlePreviewEffectRegistry::Get()->Set(world->GetRuntimeId(), effectId, data);
    world->StartSimulation();
    world->Tick(0.f);
    world->Tick(0.1f);
    EXPECT_GT(system->GetActiveParticleCount(), 0u);

    ParticlePreviewEffectRegistry::Get()->Clear(world->GetRuntimeId(), effectId);
    world->Tick(0.1f);
    EXPECT_EQ(system->GetActiveParticleCount(), 0u);
    world.Reset(nullptr);
}

TEST(ParticleWorld, ComponentLifecycleAndDetachAreStableWithoutAnEffect)
{
    CounterPtr<World> world(World::CreateWorld());
    ASSERT_TRUE(world);
    auto *system = new ParticleSystem();
    world->AddSubSystem(Name(ParticleSystem::NAME.data()), system);
    auto *actor = world->CreateActor();
    ASSERT_TRUE(actor);
    auto *component = actor->AddComponent<ParticleComponent>();
    ASSERT_TRUE(component);
    EXPECT_TRUE(component->GetAttachment());
    component->SetEffect(Uuid::Create());
    world->StartSimulation();
    world->Tick(0.1f);
    EXPECT_EQ(system->GetActiveParticleCount(), 0u);
    actor->RemoveComponent<ParticleComponent>();
    world->Tick(0.1f);
    EXPECT_EQ(system->GetActiveParticleCount(), 0u);
    world.Reset(nullptr);
}

TEST(ParticleWorld, ConfigValidationRangeIsExplicit)
{
    ParticleWorldConfig config;
    std::string         error;
    config.maxParticles = 0;
    EXPECT_FALSE(ValidateParticleWorldConfig(config, error));
    config.maxParticles = 16u * 1024u * 1024u + 1;
    EXPECT_FALSE(ValidateParticleWorldConfig(config, error));
    config.maxParticles = 1024;
    EXPECT_TRUE(ValidateParticleWorldConfig(config, error));
    EXPECT_TRUE(error.empty());
    config.lodMinRate = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(ValidateParticleWorldConfig(config, error));
    config.lodMinRate = .5f;
    config.lodEnd     = config.lodStart - 1.f;
    EXPECT_FALSE(ValidateParticleWorldConfig(config, error));
}
