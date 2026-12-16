//
// Created on 2026/11/10.
//
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <content/assets/ContentReflection.h>
#include <content/assets/WorldSource.h>
#include <framework/interface/Interface.h>
#include <weather/adaptor/CelestialLightComponent.h>
#include <weather/adaptor/EnvironmentComponent.h>
#include <weather/adaptor/EnvironmentRenderSource.h>
#include <weather/render/EnvironmentRenderFeature.h>

#include <aurora/adaptor/AuroraReflection.h>
#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>
#include <content/assets/WorldAsset.h>
#include <core/file/FileSystem.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>
#include <gtest/gtest.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <weather/assets/WeatherArchive.h>

#include "SceneExtensionTestSupport.h"

using namespace sky;
using namespace sky::weather;

TEST(EnvironmentSource, WorldsFreezeIndependentlyAndErrorsAreAtomic)
{
    aurora::test::SceneExtensionRetirementScope scope;
    const auto           a = Uuid::Create(), b = Uuid::Create();
    EnvironmentComponent first, second, duplicate;
    auto                *registry = EnvironmentRegistry::Get();
    ASSERT_TRUE(registry->Attach(a, first));
    ASSERT_TRUE(registry->Attach(b, second));
    EXPECT_FALSE(registry->Attach(a, duplicate));
    registry->Detach(a, duplicate);
    ASSERT_NE(registry->Find(a), nullptr);
    EnvironmentRenderSource             source({aurora::BuiltinRenderFeatureIndex::WEATHER, 1});
    aurora::SceneExtensionSourceView    views[] = {{a, {0, 1}}, {b, {1, 1}}};
    aurora::SceneExtensionSourceContext context;
    context.scene                = {63, 1};
    context.hostEpoch            = 1;
    context.renderer.deviceEpoch = 1;
    context.shaders.sources      = std::make_shared<aurora::ShaderFileSystem>();
    context.views                = views;
    aurora::FramePacket packet;
    ASSERT_FALSE(source.Append(packet, context));
    ASSERT_EQ(packet.extensions.size(), 2u);
    ASSERT_EQ(packet.featureCommands.size(), 1u);
    const auto feature             = std::get<aurora::RegisterSceneExtension>(packet.featureCommands.front()).extension;
    auto       invalid             = second.GetSettings();
    invalid.values.fog.scaleHeight = 0.f;
    EXPECT_FALSE(second.SetSettings(invalid));
    EXPECT_GT(second.GetSettings().values.fog.scaleHeight, 0.f);
    views[1].world = {};
    aurora::FramePacket failed;
    EXPECT_TRUE(source.Append(failed, context));
    EXPECT_TRUE(failed.extensions.empty());
    EXPECT_TRUE(failed.featureCommands.empty());
    EXPECT_FALSE(feature->Validate(packet.extensions[1]));
    views[1].world = b;
    registry->Detach(b, second);
    aurora::FramePacket next;
    ASSERT_FALSE(source.Append(next, context));
    EXPECT_EQ(next.extensions.size(), 1u);
    EXPECT_TRUE(next.featureCommands.empty());
    ++context.hostEpoch;
    aurora::FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    EXPECT_EQ(restarted.featureCommands.size(), 1u);
    source.RequestRetire();
    std::vector<aurora::SceneExtensionRetirement> retired;
    aurora::SceneExtensionRetirementQueue::Get()->Drain(retired);
    ASSERT_EQ(retired.size(), 1u);
    EXPECT_EQ(retired.front().extension, (aurora::RenderFeatureId{aurora::BuiltinRenderFeatureIndex::WEATHER, 1}));
    registry->Detach(a, first);
}

TEST(EnvironmentSource, HostShaderContextIsRequiredAndOwnedByEachRegisteredFeature)
{
    EnvironmentRenderSource             source({aurora::BuiltinRenderFeatureIndex::WEATHER, 1});
    aurora::SceneExtensionSourceContext context;
    context.scene     = {aurora::BuiltinRenderFeatureIndex::EDITOR_SCENE, 1};
    context.hostEpoch = context.renderer.deviceEpoch = 1;
    aurora::FramePacket first;
    EXPECT_TRUE(source.Append(first, context));
    EXPECT_TRUE(first.featureCommands.empty());
    context.shaders.sources                          = std::make_shared<aurora::ShaderFileSystem>();
    std::weak_ptr<aurora::ShaderFileSystem> previous = context.shaders.sources;
    ASSERT_FALSE(source.Append(first, context));
    ASSERT_EQ(first.featureCommands.size(), 1u);
    const auto *oldFeature   = std::get<aurora::RegisterSceneExtension>(first.featureCommands.front()).extension.get();
    context.shaders.products = FileSystemPtr(new aurora::ShaderFileSystem());
    aurora::FramePacket changedProducts;
    EXPECT_TRUE(source.Append(changedProducts, context));
    EXPECT_TRUE(changedProducts.featureCommands.empty());
    context.shaders.products.Reset(nullptr);
    context.shaders.sources = std::make_shared<aurora::ShaderFileSystem>();
    aurora::FramePacket rejected;
    EXPECT_TRUE(source.Append(rejected, context));
    EXPECT_TRUE(rejected.featureCommands.empty());
    ++context.hostEpoch;
    aurora::FramePacket restarted;
    ASSERT_FALSE(source.Append(restarted, context));
    ASSERT_EQ(restarted.featureCommands.size(), 1u);
    EXPECT_NE(std::get<aurora::RegisterSceneExtension>(restarted.featureCommands.front()).extension.get(), oldFeature);
    EXPECT_FALSE(previous.expired());
    first.featureCommands.clear();
    EXPECT_TRUE(previous.expired());
}

TEST(EnvironmentSource, RealComponentRejectsDuplicatesAndDetachesOnReset)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    const auto id        = world->GetRuntimeId();
    auto       first     = std::make_unique<Actor>(Uuid::Create());
    auto      *component = first->AddComponent<EnvironmentComponent>();
    ASSERT_TRUE(component);
    auto settings                  = component->GetSettings();
    settings.values.fog.extinction = 0.3f;
    settings.weather               = {true, true, true, true, true};
    ASSERT_TRUE(component->SetSettings(settings));
    std::stringstream stream;
    OStreamArchive    output(stream);
    {
        JsonOutputArchive writer(output);
        component->SaveJson(writer);
    }
    EnvironmentComponent restored;
    IStreamArchive       input(stream);
    JsonInputArchive     reader(input);
    restored.LoadJson(reader);
    EXPECT_FLOAT_EQ(restored.GetSettings().values.fog.extinction, 0.3f);
    EXPECT_TRUE(restored.GetSettings().weather.fogExtinction);
    EXPECT_TRUE(restored.GetSettings().weather.cloudCoverage);
    EXPECT_TRUE(restored.GetSettings().weather.cloudWind);
    EXPECT_TRUE(restored.GetSettings().weather.simulationClock);
    EXPECT_TRUE(restored.GetSettings().weather.requireWeather);
    ASSERT_TRUE(world->TryAttachToWorld(first));
    auto second = std::make_unique<Actor>(Uuid::Create());
    second->AddComponent<EnvironmentComponent>();
    EXPECT_FALSE(world->TryAttachToWorld(second));
    ASSERT_NE(EnvironmentRegistry::Get()->Find(id), nullptr);
    EXPECT_FLOAT_EQ(EnvironmentRegistry::Get()->Find(id)->values.fog.extinction, 0.3f);
    world->Reset();
    EXPECT_EQ(EnvironmentRegistry::Get()->Find(id), nullptr);
    EXPECT_TRUE(world->TryAttachToWorld(second));
}

int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    aurora::RegisterAuroraAssetTypes(SerializationContext::Get());
    aurora::RegisterAuroraRuntimeTypes(SerializationContext::Get());
    RegisterWeatherMetadata(SerializationContext::Get());
    EnvironmentComponent::Reflect(SerializationContext::Get());
    CelestialLightComponent::Reflect(SerializationContext::Get());
    return RUN_ALL_TESTS();
}

TEST(EnvironmentSource, PhysicalEnvironmentRoundTripsWorldAndReattachesAfterRestart)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto *actor       = world->CreateActor("Weather Environment");
    auto *environment = actor->AddComponent<EnvironmentComponent>();
    ASSERT_TRUE(environment);
    auto settings                       = environment->GetSettings();
    settings.celestial.enabled          = true;
    settings.celestial.unit             = CelestialLightUnit::LUX;
    settings.celestial.sunIntensity     = 120000.f;
    settings.celestial.moonIntensity    = .25f;
    settings.values.physical.steps      = 32;
    settings.values.physical.lightSteps = 4;
    settings.values.physical.ambient    = 0;
    settings.values.clouds.coverage     = 0.6f;
    settings.values.clouds.height       = 1500;
    settings.values.clouds.scale        = 3000;
    ASSERT_TRUE(environment->SetSettings(settings));
    auto *display = actor->AddComponent<aurora::EnvironmentComponent>();
    display->SetExposureMode(aurora::RenderExposureMode::EV100);
    display->SetExposure(15.f);
    for (bool moon : {false, true}) {
        auto light = std::make_unique<Actor>(Uuid::Create());
        light->SetName(moon ? "Weather Moon" : "Weather Sun");
        ASSERT_TRUE(light->AddComponent<aurora::DirectLightComponent>());
        auto *binding = light->AddComponent<CelestialLightComponent>();
        ASSERT_TRUE(binding);
        binding->SetMoon(moon);
        ASSERT_TRUE(world->TryAttachToWorld(light));
    }
    std::stringstream stream;
    OStreamArchive    output(stream);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    const auto saved = stream.str();
    world->Reset();
    for (uint32_t restart = 0; restart < 2; ++restart) {
        WorldPtr          restored(World::CreateWorld());
        std::stringstream source(saved);
        IStreamArchive    input(source);
        JsonInputArchive  reader(input);
        std::string       error;
        ASSERT_TRUE(LoadWorldJson(reader, restored, error)) << error;
        ASSERT_TRUE(restored->Build({}));
        ASSERT_EQ(restored->GetActors().size(), 3u);
        const auto *config = EnvironmentRegistry::Get()->Find(restored->GetRuntimeId());
        ASSERT_TRUE(config);
        EXPECT_EQ(config->values.physical.steps, 32u);
        EXPECT_FLOAT_EQ(config->values.clouds.coverage, 0.6f);
        EXPECT_TRUE(config->celestial.enabled);
        EXPECT_EQ(config->celestial.unit, CelestialLightUnit::LUX);
        EXPECT_FLOAT_EQ(config->celestial.sunIntensity, 120000.f);
    }
}

TEST(EnvironmentSource, CelestialBindingsOverrideExtractionWithoutChangingAuthoring)
{
    struct EmptyResources final : aurora::ISceneResourceSource {
        aurora::SceneResourceResult ResolveMesh(const Uuid &, const Uuid &, aurora::RendererInfo) override
        {
            return {};
        }
    };
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto  environment         = std::make_unique<Actor>(Uuid::Create());
    auto *settings            = environment->AddComponent<EnvironmentComponent>();
    auto  config              = settings->GetSettings();
    config.celestial.enabled  = true;
    config.celestial.latitude = 0.f;
    ASSERT_TRUE(settings->SetSettings(config));
    ASSERT_TRUE(world->TryAttachToWorld(environment));
    auto  sun      = std::make_unique<Actor>(Uuid::Create());
    auto *authored = sun->AddComponent<aurora::DirectLightComponent>();
    authored->SetIntensity(7.f);
    sun->AddComponent<CelestialLightComponent>();
    const auto sunId = sun->GetUuid();
    ASSERT_TRUE(world->TryAttachToWorld(sun));
    auto duplicate = std::make_unique<Actor>(Uuid::Create());
    duplicate->AddComponent<aurora::DirectLightComponent>();
    duplicate->AddComponent<CelestialLightComponent>();
    EXPECT_FALSE(world->TryAttachToWorld(duplicate));
    WeatherLightInputs provider;
    auto              *api = Interface<aurora::ISceneLightInputProvider>::Get();
    ASSERT_EQ(api->GetApi(), nullptr);
    api->Register(provider);
    struct Cleanup {
        ~Cleanup()
        {
            Interface<aurora::ISceneLightInputProvider>::Get()->UnRegister();
        }
    } cleanup;
    aurora::RenderSceneBridge bridge({aurora::API::VULKAN, 1}, std::make_shared<EmptyResources>());
    bridge.SetWorld(world.Get());
    aurora::FramePacket packet;
    packet.sequence = 1;
    ASSERT_FALSE(bridge.Append(packet, {0, 1}));
    ASSERT_TRUE(bridge.GetIssues().empty());
    bool found = false;
    for (const auto &command : packet.commands)
        if (const auto *created = std::get_if<aurora::CreateRenderEntity>(&command)) {
            if (created->light && created->light->kind == aurora::RenderLightKind::DIRECTIONAL) {
                found = true;
                EXPECT_NEAR(created->light->direction.y, -1.f, 0.00001f);
                EXPECT_FLOAT_EQ(created->light->color.x, 10.f * 0.318309886f);
            }
        }
    EXPECT_TRUE(found);
    EXPECT_FLOAT_EQ(authored->GetIntensity(), 7.f);
    config.celestial.unit = CelestialLightUnit::END;
    EXPECT_FALSE(settings->SetSettings(config));
    EXPECT_EQ(settings->GetSettings().celestial.unit, CelestialLightUnit::LEGACY_RELATIVE);
    aurora::FramePacket unchanged;
    unchanged.sequence = 2;
    ASSERT_FALSE(bridge.Append(unchanged, {0, 1}));
    EXPECT_TRUE(bridge.GetIssues().empty());
    EXPECT_TRUE(unchanged.commands.empty());
    config.celestial.unit = CelestialLightUnit::LEGACY_RELATIVE;
    ASSERT_TRUE(settings->SetSettings(config));
    aurora::FramePacket recovered;
    recovered.sequence = 3;
    ASSERT_FALSE(bridge.Append(recovered, {0, 1}));
    EXPECT_TRUE(recovered.commands.empty());
    EXPECT_TRUE(bridge.GetIssues().empty());
    config.celestial.unit         = CelestialLightUnit::LUX;
    config.celestial.sunIntensity = 120000.f;
    ASSERT_TRUE(settings->SetSettings(config));
    const auto physical = provider.Evaluate(world->GetRuntimeId(), sunId, {});
    ASSERT_TRUE(std::holds_alternative<std::optional<aurora::RenderLightDesc>>(physical));
    const auto &physicalLight = *std::get<std::optional<aurora::RenderLightDesc>>(physical);
    EXPECT_EQ(physicalLight.unit, aurora::RenderLightUnit::PHOTOMETRIC);
    EXPECT_NEAR(physicalLight.intensity, 120000.f, .02f);
    EXPECT_NEAR(physicalLight.color.x * .2126f + physicalLight.color.y * .7152f + physicalLight.color.z * .0722f, 1.f, .00001f);
    config.celestial.hour         = 0.f;
    config.celestial.unit         = CelestialLightUnit::LEGACY_RELATIVE;
    config.celestial.sunIntensity = 10.f;
    ASSERT_TRUE(settings->SetSettings(config));
    auto dark = provider.Evaluate(world->GetRuntimeId(), sunId, {});
    ASSERT_TRUE(std::holds_alternative<std::optional<aurora::RenderLightDesc>>(dark));
    EXPECT_FLOAT_EQ(std::get<std::optional<aurora::RenderLightDesc>>(dark)->color.x, 0.f);
    const auto old = world->GetRuntimeId();
    world->Reset();
    EXPECT_EQ(std::get<const CelestialLightSettings *>(CelestialLightRegistry::Get()->Find(old, sunId)), nullptr);
}

TEST(EnvironmentSource, PhysicalUnitJsonRejectsWideAndMalformedIntegersWithoutPublication)
{
    for (const auto *json : {"2", "4294967295", "18446744073709551615", "-1", "\"Lux\"", "[]", "[1]", "[1,999]"}) {
        std::stringstream text(json);
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        auto              unit = CelestialLightUnit::LUX;
        reader.LoadValueObject(unit);
        EXPECT_FALSE(reader.GetError().empty()) << json;
        EXPECT_EQ(unit, CelestialLightUnit::LUX);
    }
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto *component         = world->CreateActor()->AddComponent<EnvironmentComponent>();
    auto  settings          = component->GetSettings();
    settings.celestial.unit = CelestialLightUnit::LUX;
    ASSERT_TRUE(component->SetSettings(settings));
    std::stringstream text;
    OStreamArchive    output(text);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    const auto valid = text.str();
    const auto at    = valid.find("\"unit\": 1");
    ASSERT_NE(at, std::string::npos);
    const auto cook = [](const std::string &json, WorldAssetData &out, std::string &error) {
        std::stringstream source(json);
        IStreamArchive    input(source);
        return CookWorldJson(input, out, error);
    };
    WorldAssetData product;
    std::string    error;
    ASSERT_TRUE(cook(valid, product, error)) << error;
    const auto retained = product.actors.front().uuid;
    for (const auto *value : {"2", "4294967295", "18446744073709551615", "-1", "\"Lux\"", "[]", "[1]", "[1,999]"}) {
        auto invalid = valid;
        invalid.replace(at, 9, std::string("\"unit\": ") + value);
        std::stringstream source(invalid);
        IStreamArchive    input(source);
        JsonInputArchive  reader(input);
        WorldPtr          restored(World::CreateWorld());
        EXPECT_FALSE(LoadWorldJson(reader, restored, error)) << value;
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_TRUE(restored->GetActors().empty());
        EXPECT_FALSE(cook(invalid, product, error));
        ASSERT_FALSE(product.actors.empty());
        EXPECT_EQ(product.actors.front().uuid, retained);
    }
    auto legacy = valid;
    ASSERT_EQ(legacy[at + 9], ',');
    legacy.erase(at, 10);
    ASSERT_TRUE(cook(legacy, product, error)) << error;
    WorldPtr restored;
    ASSERT_TRUE(InstantiateWorldAsset(product, restored, error)) << error;
    const auto *actual = restored->GetActors().front()->GetComponent<EnvironmentComponent>();
    ASSERT_NE(actual, nullptr);
    EXPECT_EQ(actual->GetSettings().celestial.unit, CelestialLightUnit::LEGACY_RELATIVE);
}

TEST(EnvironmentSource, InvalidJsonAndCookPreserveAttachedEnvironmentAndPreviousProduct)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto *component = world->CreateActor()->AddComponent<EnvironmentComponent>();
    ASSERT_NE(component, nullptr);
    const auto        saved      = component->GetSettings();
    const auto        attachment = EnvironmentRegistry::Get()->GetAttachment(world->GetRuntimeId());
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    const auto original = source.str();
    const auto encode   = [](const rapidjson::Value &value) {
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        EXPECT_TRUE(value.Accept(writer));
        return std::string(buffer.GetString(), buffer.GetSize());
    };
    const auto cook = [](const std::string &text, WorldAssetData &product, std::string &error) {
        std::stringstream stream(text);
        IStreamArchive    input(stream);
        return CookWorldJson(input, product, error);
    };
    const auto encodeProduct = [](const WorldAssetData &product) {
        std::stringstream   bytes;
        OStreamArchive      output(bytes);
        BinaryOutputArchive writer(output);
        product.Save(writer);
        EXPECT_TRUE(writer.IsValid());
        return bytes.str();
    };
    WorldAssetData product;
    std::string    error;
    ASSERT_TRUE(cook(original, product, error)) << error;
    const auto previousProduct = encodeProduct(product);
    for (uint32_t field = 0; field < 3; ++field) {
        SCOPED_TRACE(field);
        rapidjson::Document json;
        json.Parse(original.c_str());
        ASSERT_FALSE(json.HasParseError());
        auto &data = json["actors"][0]["components"][0]["data"];
        data["elements"]["enabled"].SetBool(false);
        auto &values = data["elements"]["values"]["elements"];
        if (field == 0)
            values["fog"]["elements"]["scaleHeight"].SetFloat(0.f);
        else if (field == 1)
            values["clouds"]["elements"]["coverage"].SetFloat(2.f);
        else
            values["fog"]["elements"]["scaleHeight"].SetString("invalid", json.GetAllocator());
        std::stringstream text(encode(data));
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        component->LoadJson(reader);
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_EQ(component->GetSettings().enabled, saved.enabled);
        EXPECT_FLOAT_EQ(component->GetSettings().values.fog.scaleHeight, saved.values.fog.scaleHeight);
        EXPECT_FLOAT_EQ(component->GetSettings().values.clouds.coverage, saved.values.clouds.coverage);
        EXPECT_EQ(EnvironmentRegistry::Get()->GetAttachment(world->GetRuntimeId()), attachment);
        EXPECT_FALSE(cook(encode(json), product, error));
        EXPECT_FALSE(error.empty());
        EXPECT_EQ(encodeProduct(product), previousProduct);
    }
}

TEST(EnvironmentSource, MissingFogFieldsCookWithExplicitDefaultsAndPreserveAuthoredValues)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto *component                              = world->CreateActor()->AddComponent<EnvironmentComponent>();
    auto  settings                               = component->GetSettings();
    settings.values.fog.directionalExponent      = 8.f;
    settings.values.fog.directionalStartDistance = 250.f;
    settings.values.physical.volumetricFog       = true;
    ASSERT_TRUE(component->SetSettings(settings));
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    const auto original = source.str();
    const auto encode   = [](const WorldAssetData &value) {
        std::stringstream   bytes;
        OStreamArchive      output(bytes);
        BinaryOutputArchive writer(output);
        value.Save(writer);
        EXPECT_TRUE(writer.IsValid());
        return bytes.str();
    };
    for (uint32_t omitted = 0; omitted < 8; ++omitted) {
        SCOPED_TRACE(omitted);
        rapidjson::Document json;
        json.Parse(original.c_str());
        ASSERT_FALSE(json.HasParseError());
        auto &values = json["actors"][0]["components"][0]["data"]["elements"]["values"]["elements"];
        if (omitted & 1u)
            ASSERT_TRUE(values["fog"]["elements"].RemoveMember("directionalExponent"));
        if (omitted & 2u)
            ASSERT_TRUE(values["fog"]["elements"].RemoveMember("directionalStartDistance"));
        if (omitted & 4u)
            ASSERT_TRUE(values["physical"]["elements"].RemoveMember("volumetricFog"));
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        ASSERT_TRUE(json.Accept(writer));
        std::stringstream text(buffer.GetString());
        IStreamArchive    input(text);
        WorldAssetData    product;
        std::string       error;
        ASSERT_TRUE(CookWorldJson(input, product, error)) << error;
        const auto         bytes = encode(product);
        std::stringstream  stored(bytes);
        IStreamArchive     storedInput(stored);
        BinaryInputArchive reader(storedInput);
        WorldAssetData     loaded;
        loaded.Load(reader);
        ASSERT_TRUE(reader.IsValid());
        ASSERT_TRUE(loaded.IsLoadValid()) << loaded.GetLoadError();
        WorldPtr restored;
        ASSERT_TRUE(InstantiateWorldAsset(loaded, restored, error)) << error;
        const auto *actual = restored->GetActors().front()->GetComponent<EnvironmentComponent>();
        ASSERT_NE(actual, nullptr);
        const auto &result = actual->GetSettings().values;
        EXPECT_FLOAT_EQ(result.fog.directionalExponent, omitted & 1u ? 4.f : 8.f);
        EXPECT_FLOAT_EQ(result.fog.directionalStartDistance, omitted & 2u ? 100.f : 250.f);
        EXPECT_EQ(result.physical.volumetricFog, !(omitted & 4u));

        std::stringstream directText(buffer.GetString());
        IStreamArchive    directInput(directText);
        JsonInputArchive  directReader(directInput);
        WorldPtr          direct(World::CreateWorld());
        ASSERT_TRUE(LoadWorldJson(directReader, direct, error)) << error;
        const auto *directComponent = direct->GetActors().front()->GetComponent<EnvironmentComponent>();
        ASSERT_NE(directComponent, nullptr);
        const auto &directValues = directComponent->GetSettings().values;
        EXPECT_FLOAT_EQ(directValues.fog.directionalExponent, result.fog.directionalExponent);
        EXPECT_FLOAT_EQ(directValues.fog.directionalStartDistance, result.fog.directionalStartDistance);
        EXPECT_EQ(directValues.physical.volumetricFog, result.physical.volumetricFog);

        ASSERT_TRUE(values["fog"]["elements"].RemoveMember("extinction"));
        buffer.Clear();
        writer.Reset(buffer);
        ASSERT_TRUE(json.Accept(writer));
        std::stringstream invalid(buffer.GetString());
        IStreamArchive    invalidInput(invalid);
        EXPECT_FALSE(CookWorldJson(invalidInput, product, error));
        EXPECT_NE(error.find("Missing required World field"), std::string::npos);
        EXPECT_EQ(encode(product), bytes);
    }
}

TEST(EnvironmentSource, RetirementCarriesSessionEpochsAndDefersRegistrationWhileRetiring)
{
    EnvironmentRenderSource source({aurora::BuiltinRenderFeatureIndex::WEATHER, 3});
    aurora::test::ExpectSceneExtensionRetirementContract(source, aurora::BuiltinRenderFeatureIndex::WEATHER, 5, 11);
}

TEST(EnvironmentSource, ProductsShaderModeWorksWithoutSourceBundle)
{
    EnvironmentRenderSource source({aurora::BuiltinRenderFeatureIndex::WEATHER, 4});
    aurora::test::ExpectProductsModeWithoutSourceBundle(source);
}
