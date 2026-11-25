//
// Created on 2026/11/10.
//

#include <cmath>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <limits>
#include <sstream>
#include <weather/assets/WeatherArchive.h>

using namespace sky;
using namespace sky::weather;

#if __has_include(<weather/WeatherSession.h>)
    #error Asset consumers must not depend on the simulation host.
#endif

TEST(WeatherArchive, PresetRoundTripAndEveryTruncationPreserveOutput)
{
    WeatherState state;
    state.rainRate = 0.2f;
    state.wind     = {1, 2, 3};
    std::stringstream   stream;
    OStreamArchive      output(stream);
    BinaryOutputArchive writer(output);
    ASSERT_FALSE(SaveWeatherPreset(writer, state));
    const auto bytes = stream.str();
    for (size_t size = 0; size <= bytes.size(); ++size) {
        std::istringstream truncated(bytes.substr(0, size));
        IStreamArchive     input(truncated);
        BinaryInputArchive reader(input);
        WeatherState       decoded;
        const auto         error = LoadWeatherPreset(reader, decoded);
        EXPECT_EQ(bool(error), size != bytes.size());
        EXPECT_FLOAT_EQ(decoded.rainRate, size == bytes.size() ? state.rainRate : 0.f);
    }
}

TEST(WeatherArchive, CheckpointRoundTripAndInvalidBooleanAreTransactional)
{
    WeatherCheckpoint checkpoint;
    checkpoint.source.wind        = {-3, 0, 1};
    checkpoint.target.rainRate    = 1.f;
    checkpoint.transitionDuration = 2.0;
    checkpoint.simulationSeconds  = 0.5;
    checkpoint.paused             = true;
    std::stringstream   stream;
    OStreamArchive      output(stream);
    BinaryOutputArchive writer(output);
    ASSERT_FALSE(SaveWeatherCheckpoint(writer, checkpoint));
    const auto bytes = stream.str();
    for (size_t size = 0; size <= bytes.size(); ++size) {
        std::istringstream data(bytes.substr(0, size));
        IStreamArchive     input(data);
        BinaryInputArchive reader(input);
        WeatherCheckpoint  decoded;
        const auto         error = LoadWeatherCheckpoint(reader, decoded);
        EXPECT_EQ(bool(error), size != bytes.size());
        EXPECT_EQ(decoded.paused, size == bytes.size());
    }
    auto corrupt = bytes;
    corrupt.replace(corrupt.size() - sizeof(uint32_t), sizeof(uint32_t), sizeof(uint32_t), char(0xff));
    std::istringstream data(corrupt);
    IStreamArchive     input(data);
    BinaryInputArchive reader(input);
    WeatherCheckpoint  decoded;
    EXPECT_TRUE(LoadWeatherCheckpoint(reader, decoded));
    EXPECT_DOUBLE_EQ(decoded.simulationSeconds, 0.0);
}

TEST(WeatherArchive, RejectInvalidValuesAndUnknownVersion)
{
    WeatherState state;
    state.humidity = -1.f;
    std::stringstream   stream;
    OStreamArchive      output(stream);
    BinaryOutputArchive writer(output);
    EXPECT_TRUE(SaveWeatherPreset(writer, state));
    EXPECT_TRUE(stream.str().empty());
    ASSERT_FALSE(SaveWeatherPreset(writer, WeatherState{}));
    auto bytes = stream.str();
    bytes[4]   = char(99);
    std::istringstream data(bytes);
    IStreamArchive     input(data);
    BinaryInputArchive reader(input);
    EXPECT_TRUE(LoadWeatherPreset(reader, state));
    EXPECT_FLOAT_EQ(state.humidity, -1.f);
}

TEST(WeatherArchive, ReflectedConfigRoundTripsThroughExistingJsonArchive)
{
    WeatherConfig config;
    config.initial.rainRate = .3f;
    config.initial.wind     = {-5.f, 2.f, 1.f};
    config.daySeconds       = 600.0;
    std::stringstream stream;
    OStreamArchive    output(stream);
    {
        JsonOutputArchive writer(output);
        writer.SaveValueObject(config);
    }
    IStreamArchive   input(stream);
    JsonInputArchive reader(input);
    WeatherConfig    restored;
    reader.LoadValueObject(restored);
    EXPECT_FLOAT_EQ(restored.initial.rainRate, config.initial.rainRate);
    EXPECT_FLOAT_EQ(restored.initial.wind.x, -5.f);
    EXPECT_DOUBLE_EQ(restored.daySeconds, 600.0);
    EXPECT_FALSE(ValidateWeatherConfig(restored));
}

TEST(WeatherArchive, ReflectedConfigBoundsAgreeWithDomainValidation)
{
    const auto *node = GetTypeNode(TypeInfo<WeatherConfig>::RegisteredId());
    ASSERT_NE(node, nullptr);
    struct TimeBound {
        const char *name;
        double WeatherConfig::*member;
        CommonPropertyKey      key;
        double                 outside;
    };
    const TimeBound timeBounds[] = {
        {"stepSeconds", &WeatherConfig::stepSeconds, CommonPropertyKey::RANGE_MIN, 0.0},
        {"stepSeconds", &WeatherConfig::stepSeconds, CommonPropertyKey::RANGE_MAX, std::numeric_limits<double>::infinity()},
        {"daySeconds", &WeatherConfig::daySeconds, CommonPropertyKey::RANGE_MIN, 0.0},
        {"daySeconds", &WeatherConfig::daySeconds, CommonPropertyKey::RANGE_MAX, std::numeric_limits<double>::infinity()},
        {"timeScale", &WeatherConfig::timeScale, CommonPropertyKey::RANGE_MAX, std::numeric_limits<double>::infinity()}};
    for (const auto &bound : timeBounds) {
        SCOPED_TRACE(bound.name);
        const auto &properties = node->members.at(bound.name).properties;
        const auto  found      = properties.find(static_cast<uint32_t>(bound.key));
        ASSERT_NE(found, properties.end());
        const auto *value = found->second.GetAsConst<double>();
        ASSERT_NE(value, nullptr);
        WeatherConfig config;
        config.*bound.member = *value;
        EXPECT_FALSE(ValidateWeatherConfig(config));
        config.*bound.member = std::nextafter(*value, bound.outside);
        EXPECT_TRUE(ValidateWeatherConfig(config));
    }
    struct CapacityBound {
        const char *name;
        uint32_t WeatherConfig::*member;
    };
    const CapacityBound capacities[] = {{"maxSteps", &WeatherConfig::maxSteps}, {"commandCapacity", &WeatherConfig::commandCapacity}};
    for (const auto &bound : capacities) {
        SCOPED_TRACE(bound.name);
        const auto &properties = node->members.at(bound.name).properties;
        const auto  found      = properties.find(static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX));
        ASSERT_NE(found, properties.end());
        const auto *value = found->second.GetAsConst<uint32_t>();
        ASSERT_NE(value, nullptr);
        WeatherConfig config;
        config.*bound.member = *value;
        EXPECT_FALSE(ValidateWeatherConfig(config));
        ++(config.*bound.member);
        EXPECT_TRUE(ValidateWeatherConfig(config));
    }
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    RegisterWeatherMetadata(SerializationContext::Get());
    return RUN_ALL_TESTS();
}
