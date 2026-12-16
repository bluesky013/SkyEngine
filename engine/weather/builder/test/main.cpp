//
// Created on 2026/12/13.
//

#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <weather/assets/WeatherArchive.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::weather::RegisterWeatherMetadata(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
