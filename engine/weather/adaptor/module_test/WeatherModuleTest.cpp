//
// Created on 2026/11/10.
//

#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>
#include <framework/application/ModuleManager.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <weather/IWeatherSession.h>
#if WEATHER_TEST_PARTICLE
    #include <particle/ParticleInputs.h>
#endif

using namespace sky;
using namespace sky::weather;

TEST(WeatherModules, ProcessMetadataSurvivesManagerReplacementAndLiveSessionShutdown)
{
    struct PlatformScope {
        ~PlatformScope()
        {
            Platform::Get()->Shutdown();
        }
    } platform;
    ASSERT_TRUE(Platform::Get()->Init({}));
    EXPECT_EQ(ModuleManager::GetBuildOption("SKY_BUILD_WEATHER"), std::optional<bool>(true));
    for (uint32_t attempt = 0; attempt < 2; ++attempt) {
        ModuleManager manager;
        ASSERT_TRUE(manager.RegisterModule({"Weather.Metadata", {}}));
        ASSERT_TRUE(manager.RegisterModule({"Weather.World", {"Weather.Metadata"}}));
        ASSERT_TRUE(manager.RegisterModule({"Aurora.Metadata", {"Animation.GraphAssets"}}));
        ASSERT_TRUE(manager.RegisterModule({"Aurora.Render", {"Aurora.Metadata"}}));
        ASSERT_TRUE(manager.RegisterModule({"Weather.Render", {"Weather.Metadata", "Aurora.Render"}}));
#if WEATHER_TEST_PARTICLE
        ASSERT_TRUE(manager.RegisterModule({"Particle.Assets", {}}));
        ASSERT_TRUE(manager.RegisterModule({"Particle.World", {"Particle.Assets"}}));
        ASSERT_TRUE(manager.RegisterModule({"Weather.Particle", {"Weather.Metadata", "Weather.World", "Particle.World"}}));
#endif
        ASSERT_TRUE(manager.TopoSort());
        StartArguments arguments;
        arguments.args = {"Weather.ModuleTest", "--aurora-provider-only"};
        ASSERT_TRUE(manager.LoadModules(arguments));
        ASSERT_TRUE(manager.IsModuleInitialized("Weather.World"));
        ASSERT_TRUE(manager.IsModuleInitialized("Weather.Render"));
        EXPECT_NE(Interface<aurora::ISceneLightInputProvider>::Get()->GetApi(), nullptr);
#if WEATHER_TEST_PARTICLE
        EXPECT_EQ(ModuleManager::GetBuildOption("SKY_BUILD_WEATHER_PARTICLE"), std::optional<bool>(true));
        ASSERT_TRUE(manager.IsModuleInitialized("Weather.Particle"));
        EXPECT_NE(Interface<particle::IParticleInputProvider>::Get()->GetApi(), nullptr);
#endif
        EXPECT_FALSE(aurora::SceneRenderExtensionSourceRegistry::Get()->Empty());
        ASSERT_TRUE(manager.StartModules());
        ASSERT_TRUE(WorldSubSystemRegistry::Get().IsRegistered(Name("Weather")));
        auto *provider = Interface<IWeatherWorldProvider>::Get()->GetApi();
        ASSERT_NE(provider, nullptr);
        WorldPtr  world(World::CreateWorld());
        WorldDesc desc;
        desc.subSystems.push_back({Name("Weather"), {}, true});
        ASSERT_TRUE(world->Build(desc)) << world->GetLastError();
        const auto result = provider->Resolve(world->GetRuntimeId());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IWeatherSession>>(result));
        const auto session = std::get<std::shared_ptr<IWeatherSession>>(result);
        world->StartSimulation();
        world->Tick(0.125f);
        EXPECT_EQ(session->AcquireSnapshot()->stamp.tick, 1u);
        WeatherCheckpoint checkpoint;
        ASSERT_FALSE(session->Save(checkpoint));
        ASSERT_FALSE(session->Restore(checkpoint));
        EXPECT_EQ(session->AcquireSnapshot()->stamp.clockRevision, 1u);
        ASSERT_TRUE(manager.UnLoadModules());
        EXPECT_TRUE(aurora::SceneRenderExtensionSourceRegistry::Get()->Empty());
        EXPECT_EQ(Interface<aurora::ISceneLightInputProvider>::Get()->GetApi(), nullptr);
        EXPECT_FALSE(Interface<IWeatherWorldProvider>::Get()->GetApi());
#if WEATHER_TEST_PARTICLE
        EXPECT_FALSE(Interface<particle::IParticleInputProvider>::Get()->GetApi());
#endif
        EXPECT_TRUE(session->AcquireSnapshot()->stopped);
        EXPECT_TRUE(std::holds_alternative<WeatherError>(session->Enqueue({WeatherCommandType::PAUSE})));
        world.Reset(nullptr);
    }
}
