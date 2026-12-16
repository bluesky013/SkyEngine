#include "ComplexFixture.h"
#include <core/environment/Environment.h>
#include <framework/application/ModuleManager.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <gtest/gtest.h>
#include <usd/UsdTypes.h>

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    auto *environment = sky::Environment::Get();
    sky::Platform::Get()->Init({});
    sky::SerializationContext::Get();
    sky::usd::test_fixture::RegisterComplexFixtureMetadata(sky::SerializationContext::Get());
    const auto status = sky::usd::InitializeSdkResources(environment, SKY_USD_TEST_PLUGIN_DIRECTORY);
    if (!status) {
        fprintf(stderr, "USD SDK init failed: %s (%s)\n", status.message.c_str(), status.path.c_str());
        return 1;
    }

    sky::ModuleManager modules;
    modules.RegisterModule({"Content.Metadata", {}});
    modules.RegisterModule({"Aurora.Metadata", {}});
#if defined(SKY_USD_TEST_PARTICLE)
    modules.RegisterModule({"Particle.Assets", {}});
#if defined(SKY_USD_TEST_WEATHER_PARTICLE)
    modules.RegisterModule({"Particle.World", {"Particle.Assets"}});
#endif
#endif
#if defined(SKY_USD_TEST_WEATHER)
    modules.RegisterModule({"Weather.Metadata", {}});
    modules.RegisterModule({"Weather.World", {"Weather.Metadata"}});
    modules.RegisterModule({"Weather.Render", {"Weather.Metadata", "Aurora.Metadata"}});
#if defined(SKY_USD_TEST_WEATHER_PARTICLE)
    modules.RegisterModule({"Weather.Particle", {"Weather.Metadata", "Weather.World", "Particle.World"}});
#endif
#endif
#if defined(SKY_USD_TEST_NAVIGATION)
    modules.RegisterModule({"RecastNavigation", {}});
#endif
    modules.TopoSort();
    modules.LoadModules({});

    const int result = RUN_ALL_TESTS();
    modules.UnLoadModules();
    sky::Platform::Get()->Shutdown();
    sky::Environment::Destroy();
    return result;
}
