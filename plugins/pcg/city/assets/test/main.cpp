//
// Created on 2026/12/02.
//

#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <pcg/city/assets/CityAssets.h>

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::pcg::city::RegisterCityAssets(sky::SerializationContext::Get());
    return RUN_ALL_TESTS();
}
