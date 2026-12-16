//
// Created on 2026/11/10.
//

#include <cmath>
#include <core/hash/Fnv1a.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <gtest/gtest.h>
#include <limits>
#include <sstream>
#include <weather/EnvironmentSettings.h>
#include <weather/assets/WeatherArchive.h>
#include <weather/assets/WeatherPresetAsset.h>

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

TEST(WeatherArchive, WeatherPresetSourceAndAssetDataRoundTripAndRejectInvalid)
{
    WeatherPresetSourceData source;
    source.state.temperature   = 281.25f;
    source.state.humidity      = 0.78f;
    source.state.wind          = {-4.5f, 0.5f, 2.25f};
    source.state.rainRate      = 0.004f;
    source.state.snowRate      = 0.f;
    source.state.cloudCoverage = 0.85f;
    source.state.extinction    = 0.003f;

    std::string json;
    ASSERT_TRUE(WriteWeatherPresetSource(source, json));
    WeatherPresetSourceData parsed;
    std::string             error;
    ASSERT_TRUE(ParseWeatherPresetSource(json, parsed, error)) << error;
    EXPECT_EQ(parsed.version, WEATHER_PRESET_SOURCE_VERSION);
    EXPECT_FLOAT_EQ(parsed.state.temperature, source.state.temperature);
    EXPECT_FLOAT_EQ(parsed.state.wind.x, source.state.wind.x);
    EXPECT_FLOAT_EQ(parsed.state.cloudCoverage, source.state.cloudCoverage);

    // Invalid JSON shapes and out-of-range fields fail without overwriting `parsed`.
    EXPECT_FALSE(ParseWeatherPresetSource(R"({"version":2,"state":{}})", parsed, error));
    EXPECT_FALSE(ParseWeatherPresetSource(R"({"version":1,"state":{"humidity":true}})", parsed, error));
    EXPECT_FALSE(ParseWeatherPresetSource(R"({"version":1,"state":{"wind":[1,2]}})", parsed, error));
    EXPECT_FALSE(ParseWeatherPresetSource(R"({"version":1,"state":{"temperature":-5}})", parsed, error));
    EXPECT_FLOAT_EQ(parsed.state.temperature, source.state.temperature);

    // Binary WeatherPresetAssetData round-trip and every truncation rejected cleanly.
    WeatherPresetAssetData assetData;
    assetData.sourceHash = 0x123456789abcdef0ULL;
    assetData.state      = source.state;
    assetData.valid      = true;
    std::stringstream   stream;
    OStreamArchive      output(stream);
    BinaryOutputArchive writer(output);
    assetData.Save(writer);
    const auto bytes = stream.str();
    for (size_t size = 0; size <= bytes.size(); ++size) {
        std::istringstream     truncated(bytes.substr(0, size));
        IStreamArchive         input(truncated);
        BinaryInputArchive     reader(input);
        WeatherPresetAssetData decoded;
        decoded.Load(reader);
        EXPECT_EQ(decoded.IsLoadValid(), size == bytes.size());
        if (size == bytes.size()) {
            EXPECT_EQ(decoded.sourceHash, assetData.sourceHash);
            EXPECT_FLOAT_EQ(decoded.state.rainRate, source.state.rainRate);
        }
    }
}

TEST(WeatherArchive, CheckpointV2PreservesLayersAndLoadsLegacyV1)
{
    WeatherCheckpoint checkpoint;
    checkpoint.simulationSeconds = 12.5;
    checkpoint.paused            = true;
    WeatherLayerState layer;
    layer.id                  = "storm.zone";
    layer.priority            = 42;
    layer.sourceWeight        = 0.25f;
    layer.targetWeight        = 0.9f;
    layer.fadeStart           = 10.0;
    layer.fadeDuration        = 5.0;
    layer.state.rainRate      = 0.5f;
    layer.state.cloudCoverage = 0.95f;
    checkpoint.layers.push_back(layer);

    std::stringstream   stream;
    OStreamArchive      output(stream);
    BinaryOutputArchive writer(output);
    ASSERT_FALSE(SaveWeatherCheckpoint(writer, checkpoint));
    std::istringstream inputStream(stream.str());
    IStreamArchive     input(inputStream);
    BinaryInputArchive reader(input);
    WeatherCheckpoint  decoded;
    ASSERT_FALSE(LoadWeatherCheckpoint(reader, decoded));
    ASSERT_EQ(decoded.layers.size(), 1u);
    EXPECT_EQ(decoded.layers[0].id, "storm.zone");
    EXPECT_EQ(decoded.layers[0].priority, 42);
    EXPECT_FLOAT_EQ(decoded.layers[0].targetWeight, 0.9f);
    EXPECT_FLOAT_EQ(decoded.layers[0].state.rainRate, 0.5f);
    EXPECT_TRUE(decoded.paused);

    // Construct a legacy v1 checkpoint binary stream and confirm backward-compatible loading.
    std::stringstream   v1Stream;
    OStreamArchive      v1Out(v1Stream);
    BinaryOutputArchive v1Writer(v1Out);
    auto                writeState = [&](const WeatherState &s) {
        v1Writer.SaveValue(s.temperature);
        v1Writer.SaveValue(s.humidity);
        v1Writer.SaveValue(s.wind.x);
        v1Writer.SaveValue(s.wind.y);
        v1Writer.SaveValue(s.wind.z);
        v1Writer.SaveValue(s.rainRate);
        v1Writer.SaveValue(s.snowRate);
        v1Writer.SaveValue(s.cloudCoverage);
        v1Writer.SaveValue(s.extinction);
    };
    v1Writer.SaveValue(uint32_t{0x57434b50});
    v1Writer.SaveValue(uint32_t{1});
    writeState(checkpoint.config.initial);
    v1Writer.SaveValue(checkpoint.config.stepSeconds);
    v1Writer.SaveValue(checkpoint.config.daySeconds);
    v1Writer.SaveValue(checkpoint.config.timeScale);
    v1Writer.SaveValue(checkpoint.config.maxSteps);
    v1Writer.SaveValue(checkpoint.config.commandCapacity);
    v1Writer.SaveValue(uint32_t{0});
    writeState(checkpoint.source);
    writeState(checkpoint.target);
    v1Writer.SaveValue(checkpoint.simulationSeconds);
    v1Writer.SaveValue(checkpoint.transitionStart);
    v1Writer.SaveValue(checkpoint.transitionDuration);
    v1Writer.SaveValue(checkpoint.timeDebt);
    v1Writer.SaveValue(checkpoint.timeScale);
    v1Writer.SaveValue(checkpoint.tick);
    v1Writer.SaveValue(checkpoint.nextCommandId);
    v1Writer.SaveValue(uint32_t{1});
    std::istringstream v1InStream(v1Stream.str());
    IStreamArchive     v1In(v1InStream);
    BinaryInputArchive v1Reader(v1In);
    WeatherCheckpoint  decodedV1;
    ASSERT_FALSE(LoadWeatherCheckpoint(v1Reader, decodedV1));
    EXPECT_TRUE(decodedV1.layers.empty());
    EXPECT_DOUBLE_EQ(decodedV1.simulationSeconds, 12.5);
    EXPECT_TRUE(decodedV1.paused);
}

TEST(WeatherMetadata, PublishesPersistentComponentSchemasWithoutRuntimeRenderModule)
{
    const auto *factory = ComponentFactory::Get();
    const Uuid  envId   = Uuid::CreateWithSeed(Fnv1a32("WeatherEnvironmentComponent"));
    const Uuid  lightId = Uuid::CreateWithSeed(Fnv1a32("WeatherCelestialLightComponent"));

    // Runtime component factories remain absent when only Weather.Metadata is loaded.
    EXPECT_EQ(factory->Find(envId), nullptr);
    EXPECT_EQ(factory->Find(lightId), nullptr);

    const auto *envSchema   = factory->GetPersistentDataType(envId);
    const auto *lightSchema = factory->GetPersistentDataType(lightId);
    ASSERT_NE(envSchema, nullptr);
    ASSERT_NE(lightSchema, nullptr);
    EXPECT_EQ(envSchema->registeredId, TypeInfo<EnvironmentSettings>::RegisteredId());
    EXPECT_EQ(lightSchema->registeredId, TypeInfo<CelestialLightSettings>::RegisteredId());

    const auto validator = factory->GetPersistentDataValidator(envId);
    ASSERT_NE(validator, nullptr);
    EnvironmentSettings valid;
    std::string         error;
    EXPECT_TRUE(validator(&valid, error));
    EnvironmentSettings invalid = valid;
    invalid.values.physical.steps = 3;
    EXPECT_FALSE(validator(&invalid, error));
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    RegisterWeatherMetadata(SerializationContext::Get());
    return RUN_ALL_TESTS();
}
