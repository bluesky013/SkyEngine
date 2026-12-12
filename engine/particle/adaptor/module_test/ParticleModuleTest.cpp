#include <framework/application/ModuleManager.h>
#include <framework/world/World.h>
#include <content/assets/WorldAsset.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <particle/ParticleEffect.h>
#include <particle/ParticleSchema.h>
#include <particle/assets/ParticlePreviewEffectRegistry.h>
#include <particle/world/ParticleSystem.h>
#include <particle/world/ParticleWorldConfig.h>

#include <array>

using namespace sky;

TEST(ParticleModules, WorldSubsystemRegistersAndUnregisters)
{
    StartArguments arguments;
    arguments.args = {"Particle.ModuleTest"};
    auto metadata  = std::make_unique<ModuleManager>();
    ASSERT_TRUE(metadata->RegisterModule({"Particle.Assets", {}}));
    metadata->TopoSort();
    ASSERT_TRUE(metadata->LoadModules(arguments));
    metadata->StartModules();
    auto       &registry = WorldSubSystemRegistry::Get();
    const auto *schema   = registry.GetPersistentSchema(Name("Particle"), false);
    ASSERT_NE(schema, nullptr);
    ASSERT_TRUE(schema->validate);
    ASSERT_TRUE(schema->collectAssetReferences);
    EXPECT_FALSE(registry.IsRegistered(Name("Particle")));
    WorldCookSubSystem config;
    std::string        error;
    ASSERT_TRUE(DecodeWorldConfigFields("Particle", schema->configType->registeredId, true, {}, config, error)) << error;
    auto      unavailable = WorldPtr(World::CreateWorld());
    WorldDesc desc;
    desc.subSystems.push_back({Name("Particle"), config.config, true});
    EXPECT_FALSE(unavailable->Build(desc));
    unavailable.Reset(nullptr);
    ASSERT_TRUE(metadata->UnLoadModules());
    metadata.reset();
    EXPECT_EQ(registry.GetPersistentSchema(Name("Particle"), false), schema);
    for (uint32_t session = 0; session < 2; ++session) {
        auto manager = std::make_unique<ModuleManager>();
        manager->RegisterModule({"Content.World", {"Content.Metadata"}});
        manager->RegisterModule({"Particle.Assets", {}});
        manager->RegisterModule({"Particle.World", {"Particle.Assets"}});
        manager->TopoSort();
        ASSERT_TRUE(manager->LoadModules(arguments));
        manager->StartModules();
        ASSERT_TRUE(registry.IsRegistered(Name("Particle")));
        EXPECT_EQ(registry.GetPersistentSchema(Name("Particle"), false), schema);
        auto  world = WorldPtr(World::CreateWorld());
        auto *value = desc.subSystems.front().config.GetAs<particle::ParticleWorldConfig>();
        ASSERT_NE(value, nullptr);
        value->maxParticles = 128;
        value->simulate     = false;
        ASSERT_TRUE(world->Build(desc));
        EXPECT_NE(world->GetSubSystem(Name("Particle")), nullptr);
        world.Reset(nullptr);
        WorldDesc defaults;
        defaults.subSystems.push_back({Name("Particle"), {}, true});
        world = WorldPtr(World::CreateWorld());
        EXPECT_TRUE(world->Build(defaults));
        world.Reset(nullptr);
        ASSERT_TRUE(manager->UnLoadModules());
        EXPECT_FALSE(registry.IsRegistered(Name("Particle")));
        EXPECT_EQ(registry.GetPersistentSchema(Name("Particle"), false), schema);
    }
}

TEST(ParticleModules, FactoryConsumesSimulationFlagAndWorldParticleCapacity)
{
    using namespace sky::particle;
    auto &registry = WorldSubSystemRegistry::Get();
    ASSERT_FALSE(registry.IsRegistered(Name("Particle")));
    ModuleManager manager;
    ASSERT_TRUE(manager.RegisterModule({"Content.World", {"Content.Metadata"}}));
    ASSERT_TRUE(manager.RegisterModule({"Particle.Assets", {}}));
    ASSERT_TRUE(manager.RegisterModule({"Particle.World", {"Particle.Assets"}}));
    ASSERT_TRUE(manager.TopoSort());
    ASSERT_TRUE(manager.LoadModules({}));
    manager.StartModules();
    ASSERT_TRUE(manager.IsModuleInitialized("Particle.World"));
    ASSERT_TRUE(registry.IsRegistered(Name("Particle")));

    ParticleEffectDesc effect;
    effect.fixedBounds = {{-1.F, -1.F, -1.F}, {1.F, 1.F, 1.F}};
    ParticleEmitterDesc emitter;
    emitter.name       = Name("config-proof");
    emitter.capacity   = 32;
    emitter.spawn.rate = 40.F;
    emitter.bounds     = effect.fixedBounds;
    emitter.modules.push_back({ParticleModuleType::INITIALIZE, Name("Initialize"), {}});
    emitter.renderers.push_back({});
    effect.emitters.push_back(std::move(emitter));
    const auto compiled = CompileParticleEffect(effect);
    ASSERT_TRUE(compiled.succeeded);
    auto data                                = std::make_shared<ParticleEffectAssetData>();
    data->programs                           = compiled.programs;
    data->valid                              = true;
    const auto                      effectId = Uuid::Create();
    std::array<WorldPtr, 2>         worlds;
    std::array<ParticleSystem *, 2> systems{};
    for (size_t index = 0; index < worlds.size(); ++index) {
        worlds[index] = WorldPtr(World::CreateWorld());
        ParticleWorldConfig config;
        config.maxParticles = 2;
        config.simulate     = index != 0;
        WorldDesc description;
        description.subSystems.push_back({Name("Particle"), Any(config), true});
        ASSERT_TRUE(worlds[index]->Build(description));
        auto *system = worlds[index]->GetSubSystem(Name("Particle"));
        ASSERT_NE(system, nullptr);
        // This host has loaded the sole Particle.World factory; the instance is owned by that registered implementation.
        systems[index] = static_cast<ParticleSystem *>(system);
        auto *actor    = worlds[index]->CreateActor();
        ASSERT_NE(actor, nullptr);
        auto *component = actor->AddComponent<ParticleComponent>();
        ASSERT_NE(component, nullptr);
        component->SetEffect(effectId);
    }
    EXPECT_NE(systems[0], systems[1]);
    for (const auto &world : worlds) {
        ParticlePreviewEffectRegistry::Get()->Set(world->GetRuntimeId(), effectId, data);
        world->StartSimulation();
        world->Tick(0.F);
        world->Tick(.1F);
    }
    EXPECT_EQ(systems[0]->GetActiveParticleCount(), 0U);
    EXPECT_GT(systems[1]->GetActiveParticleCount(), 0U);
    EXPECT_LE(systems[1]->GetActiveParticleCount(), 2U);
    for (auto &world : worlds) {
        world->StopSimulation();
        ParticlePreviewEffectRegistry::Get()->Clear(world->GetRuntimeId(), effectId);
        world.Reset(nullptr);
    }
    ASSERT_TRUE(manager.UnLoadModules());
    EXPECT_FALSE(registry.IsRegistered(Name("Particle")));
}
