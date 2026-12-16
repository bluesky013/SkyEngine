#include <core/environment/Environment.h>
#include <gtest/gtest.h>
#include <usd/UsdTypes.h>

#include <cstdio>

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    auto      *environment = sky::Environment::Get();
    const auto status      = sky::usd::InitializeSdkResources(environment, SKY_USD_TEST_PLUGIN_DIRECTORY);
    if (!status) {
        std::fprintf(stderr, "USD SDK init failed: %s (%s)\n", status.message.c_str(), status.path.c_str());
        return 1;
    }
    const int result = RUN_ALL_TESTS();
    sky::Environment::Destroy();
    return result;
}
