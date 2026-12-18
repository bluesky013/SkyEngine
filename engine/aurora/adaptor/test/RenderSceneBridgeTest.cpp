#include "SceneAssetFixtures.h"
#include <array>
#include <aurora/adaptor/AuroraReflection.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/InstancedStaticMeshComponent.h>
#include <aurora/adaptor/components/LodGroupComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/adaptor/renderer/RenderSceneBridge.h>
#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/pipeline/ScenePostProcess.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/renderer/IRenderer.h>
#include <aurora/renderer/ISkeletalPoseSource.h>
#include <aurora/rhi/VertexSemantic.h>
#include <content/assets/WorldAsset.h>
#include <content/assets/WorldSource.h>
#include <core/math/Vector2.h>
#include <cstring>
#include <filesystem>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/interface/Interface.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <gtest/gtest.h>
#include <limits>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <utility>

using namespace sky;
using namespace sky::aurora;
namespace {
    constexpr SceneId SCENE{0, 1};
    struct Source : ISceneResourceSource {
        std::shared_ptr<const SceneSkeletalResources> skeletal;
        SceneSkeletalResult                           ResolveSkeletal(const Uuid &, const Uuid &, const Uuid &, const Uuid &, RendererInfo) override
        {
            return pending ? SceneSkeletalResult{} : SceneSkeletalResult{skeletal};
        }
        bool             pending       = false;
        bool             staticOpaque  = false;
        uint64_t         imageRevision = 1;
        uint64_t         Revision() const override
        {
            return staticOpaque ? 2u : 1u;
        }
        SceneImageResult ResolveImage(const Uuid &id, RendererInfo info, SceneImageUsage) override
        {
            if (pending)
                return {};
            auto payload            = std::make_shared<RenderResourcePayload>();
            payload->resource       = {id, imageRevision, 2, info.deviceEpoch};
            payload->format         = Name("linear-environment");
            payload->metadata.image = RenderImageLayout{2, 1};
            payload->bytes.resize(8, 128);
            return std::shared_ptr<const RenderResourcePayload>(std::move(payload));
        }
        SceneResourceResult ResolveMesh(const Uuid &id, const Uuid &, RendererInfo info) override
        {
            if (pending)
                return {};
            auto              data = std::make_shared<SceneMeshResources>();
            RenderResourceKey mesh{id, 1, 1, info.deviceEpoch}, material{Uuid::CreateWithSeed(901), 1, 1, info.deviceEpoch};
            data->parts.push_back({0, {mesh, 1}, {material, 1}});
            if (staticOpaque)
                data->parts.back().surface = SceneSurfaceFacts::StaticOpaque();
            auto geometry = std::make_shared<RenderResourcePayload>(RenderResourcePayload{mesh, Name("mesh"), {1, 2, 3, 4}});
            data->payloads.push_back(geometry);
            data->payloads.push_back(std::make_shared<const RenderResourcePayload>(RenderResourcePayload{material, Name("material"), {5, 6, 7, 8}}));
            if (staticOpaque)
                geometry->mesh = RenderMeshData{{{0, 36, 12}}, {{0, 0, 0, Format::F_RGB32, "POSITION", 0}}, {{36, 6, IndexType::U16, {3}}}};
            return std::shared_ptr<const SceneMeshResources>(data);
        }
    };
    template <typename T>
    std::vector<T> Commands(const FramePacket &packet)
    {
        std::vector<T> result;
        for (const auto &command : packet.commands)
            if (const auto *value = std::get_if<T>(&command))
                result.push_back(*value);
        return result;
    }
    class SceneBridgeTest : public testing::Test {
    protected:
        WorldPtr                world  = World::CreateWorld();
        std::shared_ptr<Source> source = std::make_shared<Source>();
        RenderSceneBridge       bridge{{API::VULKAN, 7}, source};
        uint64_t                sequence = 0;
        FramePacket             Sync()
        {
            FramePacket packet;
            packet.sequence = ++sequence;
            EXPECT_FALSE(bridge.Append(packet, SCENE));
            return packet;
        }
        Actor *MeshActor()
        {
            auto *actor = world->CreateActor();
            actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(Uuid::CreateWithSeed(900));
            return actor;
        }
    };
} // namespace
TEST_F(SceneBridgeTest, ParentTransformAndMaterialRevisionReachOwnedPacket)
{
    auto *parent = world->CreateActor();
    auto *actor  = MeshActor();
    actor->GetComponent<TransformComponent>()->SetParentPreserveLocal(parent->GetComponent<TransformComponent>());
    bridge.SetWorld(world.Get());
    const auto first = Sync();
    ASSERT_EQ(Commands<CreateRenderEntity>(first).size(), 1u);
    parent->GetComponent<TransformComponent>()->SetLocalTranslation({2, 3, 4});
    const auto changed = Sync();
    const auto updates = Commands<SetRenderTransform>(changed);
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_TRUE(Commands<SetRenderMesh>(changed).empty());
    EXPECT_EQ(updates[0].world.v[12], 2);
    EXPECT_EQ(updates[0].world.v[13], 3);
    EXPECT_EQ(updates[0].world.v[14], 4);
    EXPECT_EQ(updates[0].revision, 1u);
    EXPECT_TRUE(Sync().commands.empty());
    bridge.SetWorld(nullptr);
    world.Reset(nullptr);
    source.reset();
    EXPECT_EQ(Commands<ResourceCpuReady>(first).front().payload.bytes, (std::vector<uint8_t>{1, 2, 3, 4}));
}
TEST_F(SceneBridgeTest, RemovedComponentWaitsForExactRetirementBeforeGenerationReuse)
{
    auto *actor = MeshActor();
    bridge.SetWorld(world.Get());
    const auto original = Commands<CreateRenderEntity>(Sync()).front().id;
    actor->RemoveComponent<StaticMeshComponent>();
    const auto removed = Sync();
    ASSERT_EQ(Commands<DestroyRenderEntity>(removed).size(), 1u);
    EXPECT_EQ(removed.releasedResources.size(), 2u);
    actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(Uuid::CreateWithSeed(900));
    const auto replacement = Commands<CreateRenderEntity>(Sync()).front().id;
    EXPECT_NE(original.entity.index, replacement.entity.index);
    bridge.OnEvent(EntityDestroyed{{SCENE, {original.entity.index, original.entity.generation + 1}}});
    bridge.OnEvent(EntityDestroyed{original});
    actor->RemoveComponent<StaticMeshComponent>();
    actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(Uuid::CreateWithSeed(900));
    const auto reused = Commands<CreateRenderEntity>(Sync()).front().id;
    EXPECT_EQ(reused.entity.index, original.entity.index);
    EXPECT_EQ(reused.entity.generation, original.entity.generation + 1);
    bridge.OnEvent(EntityDestroyed{original});
    EXPECT_TRUE(Sync().commands.empty());
}
TEST_F(SceneBridgeTest, PendingAssetsAndWorldSwitchDoNotResurrectOldObjects)
{
    MeshActor();
    source->pending = true;
    bridge.SetWorld(world.Get());
    EXPECT_TRUE(Sync().commands.empty());
    source->pending     = false;
    const auto original = Commands<CreateRenderEntity>(Sync()).front().id;
    WorldPtr   other    = World::CreateWorld();
    bridge.SetWorld(other.Get());
    const auto removed = Commands<DestroyRenderEntity>(Sync());
    ASSERT_EQ(removed.size(), 1u);
    EXPECT_EQ(removed[0].id, original);
    bridge.OnEvent(EntityDestroyed{original});
    EXPECT_TRUE(Sync().commands.empty());
}
TEST_F(SceneBridgeTest, CameraAndDirectionalLightUseWorldTransform)
{
    auto *actor = world->CreateActor();
    actor->AddComponent<CameraComponent>();
    actor->AddComponent<DirectLightComponent>();
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({0, 0, 5});
    bridge.SetWorld(world.Get());
    const auto light = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(light.size(), 1u);
    ASSERT_TRUE(light[0].light.has_value());
    EXPECT_EQ(light[0].light->kind, RenderLightKind::DIRECTIONAL);
    EXPECT_FALSE(light[0].mesh.has_value());
    const auto camera = bridge.Camera(SCENE, {0, 1}, {640, 360});
    ASSERT_TRUE(camera);
    EXPECT_EQ(camera->view.v[14], -5);
    EXPECT_EQ(camera->projection.v[15], 0);
    actor->GetComponent<TransformComponent>()->SetLocalScale({0, 0, 0});
    EXPECT_FALSE(bridge.Camera(SCENE, {0, 1}, {640, 360}));
}

TEST_F(SceneBridgeTest, PhysicalLightUnitsAndExposureRoundTripAndTriggerExtraction)
{
    auto *actor = world->CreateActor();
    auto *light = actor->AddComponent<DirectLightComponent>();
    bridge.SetWorld(world.Get());
    const auto initial = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(initial.size(), 1u);
    ASSERT_TRUE(initial.front().light.has_value());
    EXPECT_EQ(initial.front().light->unit, RenderLightUnit::LEGACY_RELATIVE);
    light->SetUnit(RenderLightUnit::PHOTOMETRIC);
    light->SetIntensity(120000.f);
    const auto updated = Commands<SetRenderLight>(Sync());
    ASSERT_EQ(updated.size(), 1u);
    EXPECT_EQ(updated.front().light.unit, RenderLightUnit::PHOTOMETRIC);
    EXPECT_FLOAT_EQ(updated.front().light.intensity, 120000.f);
    std::stringstream stream;
    StreamArchive     storage(stream);
    {
        JsonOutputArchive writer(storage);
        light->SaveJson(writer);
    }
    DirectLightComponent restored;
    JsonInputArchive     reader(storage);
    restored.LoadJson(reader);
    EXPECT_TRUE(reader.GetError().empty());
    EXPECT_EQ(restored.GetUnit(), RenderLightUnit::PHOTOMETRIC);
    EnvironmentComponent environment;
    environment.SetExposureMode(RenderExposureMode::EV100);
    environment.SetExposure(15.f);
    environment.SetLensTransmittance(0.78f);
    environment.SetToneMap(RenderToneMapMode::FILMIC_CALIBRATED);
    environment.SetAtmosphereMultipleScattering(false);
    environment.SetCloudMultipleScattering(false);
    environment.SetGroundAlbedo({0.1f, 0.25f, 0.75f});
    SceneGiSettings gi;
    gi.SetEnabled(true);
    gi.origin       = {-3, 2, -7};
    gi.countZ       = 12;
    gi.method       = SceneGiMethod::VCT_PROBES;
    gi.vctConeCount = 7;
    gi.debug        = SceneGiDebug::INDIRECT_ONLY;
    environment.SetGiSettings(gi);
    std::stringstream environmentText;
    StreamArchive     environmentStorage(environmentText);
    {
        JsonOutputArchive writer(environmentStorage);
        environment.SaveJson(writer);
    }
    EnvironmentComponent loaded;
    JsonInputArchive     environmentReader(environmentStorage);
    loaded.LoadJson(environmentReader);
    EXPECT_TRUE(environmentReader.GetError().empty());
    EXPECT_EQ(loaded.GetExposureMode(), RenderExposureMode::EV100);
    EXPECT_FLOAT_EQ(loaded.GetExposure(), 15.f);
    EXPECT_FLOAT_EQ(loaded.GetLensTransmittance(), 0.78f);
    EXPECT_EQ(loaded.GetToneMap(), RenderToneMapMode::FILMIC_CALIBRATED);
    EXPECT_FALSE(loaded.GetAtmosphereMultipleScattering());
    EXPECT_FALSE(loaded.GetCloudMultipleScattering());
    EXPECT_FLOAT_EQ(loaded.GetGroundAlbedo().x, 0.1f);
    EXPECT_FLOAT_EQ(loaded.GetGroundAlbedo().y, 0.25f);
    EXPECT_FLOAT_EQ(loaded.GetGroundAlbedo().z, 0.75f);
    EXPECT_EQ(loaded.GetGiSettings(), gi);
}

TEST(ScenePhysicalLightingJson, RejectsEnumSentinelsWideIntegersAndWrongTypesTransactionally)
{
    const auto check = []<typename T>(T original) {
        for (const auto &json : {std::to_string(static_cast<uint32_t>(T::END)), std::string("4294967295"), std::string("18446744073709551615"),
                                 std::string("-1"), std::string("\"physical\"")}) {
            std::stringstream text(json);
            IStreamArchive    input(text);
            JsonInputArchive  reader(input);
            auto              value = original;
            reader.LoadValueObject(value);
            EXPECT_FALSE(reader.GetError().empty()) << json;
            EXPECT_EQ(value, original);
        }
    };
    check(RenderLightUnit::PHOTOMETRIC);
    check(RenderExposureMode::EV100);
    check(RenderToneMapMode::FILMIC_CALIBRATED);
    check(SceneGiDebug::INDIRECT_ONLY);
    check(SceneGiMethod::VCT_PROBES);
}

TEST(ScenePhysicalLightingJson, LegacyEnvironmentRestoresDisplayDefaultsOnReusedComponent)
{
    EnvironmentComponent environment;
    environment.SetExposure(3.f);
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        environment.SaveJson(writer);
    }
    rapidjson::Document json;
    json.Parse(source.str().c_str());
    ASSERT_FALSE(json.HasParseError());
    ASSERT_TRUE(json.HasMember("elements"));
    auto &fields = json["elements"];
    fields.RemoveMember("exposureMode");
    fields.RemoveMember("lensTransmittance");
    fields.RemoveMember("toneMap");
    fields.RemoveMember("atmosphereMultipleScattering");
    fields.RemoveMember("cloudMultipleScattering");
    fields.RemoveMember("groundAlbedo");
    fields.RemoveMember("gi");
    rapidjson::StringBuffer                    buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    json.Accept(writer);
    environment.SetExposureMode(RenderExposureMode::EV100);
    environment.SetLensTransmittance(0.78f);
    environment.SetToneMap(RenderToneMapMode::ACES_FITTED);
    environment.SetAtmosphereMultipleScattering(false);
    environment.SetCloudMultipleScattering(false);
    environment.SetGroundAlbedo({0.1f, 0.25f, 0.75f});
    SceneGiSettings gi;
    gi.SetEnabled(true);
    environment.SetGiSettings(gi);
    std::stringstream text(buffer.GetString());
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    environment.LoadJson(reader);
    EXPECT_TRUE(reader.GetError().empty());
    EXPECT_EQ(environment.GetExposureMode(), RenderExposureMode::RELATIVE_STOPS);
    EXPECT_FLOAT_EQ(environment.GetLensTransmittance(), 0.65f);
    EXPECT_EQ(environment.GetToneMap(), RenderToneMapMode::REINHARD);
    EXPECT_TRUE(environment.GetAtmosphereMultipleScattering());
    EXPECT_TRUE(environment.GetCloudMultipleScattering());
    for (uint32_t channel = 0; channel < 3; ++channel)
        EXPECT_FLOAT_EQ(environment.GetGroundAlbedo()[channel], 0.f);
    EXPECT_FLOAT_EQ(environment.GetExposure(), 3.f);
    EXPECT_EQ(environment.GetGiSettings(), SceneGiSettings{});
}

TEST(SceneGiJson, InvalidVolumePreservesPreviouslyLoadedEnvironment)
{
    EnvironmentComponent source;
    source.SetExposure(8.f);
    SceneGiSettings invalid;
    invalid.SetEnabled(true);
    invalid.countX = UINT32_MAX;
    source.SetGiSettings(invalid);
    std::stringstream text;
    StreamArchive     storage(text);
    {
        JsonOutputArchive writer(storage);
        source.SaveJson(writer);
    }
    EnvironmentComponent environment;
    environment.SetExposure(3.f);
    JsonInputArchive reader(storage);
    environment.LoadJson(reader);
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_FLOAT_EQ(environment.GetExposure(), 3.f);
    EXPECT_EQ(environment.GetGiSettings(), SceneGiSettings{});
}

TEST_F(SceneBridgeTest, GiExtractsOwnedSettingsAndRejectsInvalidEdits)
{
    auto *environment = world->CreateActor()->AddComponent<EnvironmentComponent>();
    environment->SetHdr(false);
    bridge.SetWorld(world.Get());
    const auto sync = [&] {
        FramePacket packet;
        packet.sequence = ++sequence;
        EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        return packet;
    };
    const auto disabled = sync();
    ASSERT_EQ(disabled.extensions.size(), 1u);
    EXPECT_FALSE(disabled.extensions.front().requireSceneGeometry);
    SceneGiSettings gi;
    gi.SetEnabled(true);
    environment->SetGiSettings(gi);
    const auto enabled = sync();
    ASSERT_EQ(enabled.extensions.size(), 1u);
    EXPECT_TRUE(enabled.extensions.front().requireSceneGeometry);
    SceneViewSettings expected;
    expected.gi = gi;
    EXPECT_EQ(enabled.extensions.front().bytes, SceneViewInput(Name("aurora.scene"), {0, 1}, expected).bytes);
    gi.spacing = 0;
    environment->SetGiSettings(gi);
    const auto retained = sync();
    ASSERT_EQ(retained.extensions.size(), 1u);
    EXPECT_EQ(retained.extensions.front().bytes, enabled.extensions.front().bytes);
    EXPECT_TRUE(retained.extensions.front().requireSceneGeometry);
    EXPECT_FALSE(bridge.GetIssues().empty());
    environment->SetGiSettings({});
    EXPECT_FALSE(sync().extensions.front().requireSceneGeometry);
}

TEST(ScenePhysicalLightingJson, InvalidEnvironmentJsonPreservesAllPreviouslyLoadedFields)
{
    EnvironmentComponent sourceComponent;
    sourceComponent.SetExposureMode(RenderExposureMode::EV100);
    sourceComponent.SetExposure(15.f);
    sourceComponent.SetIntensity(2.f);
    sourceComponent.SetLensTransmittance(0.78f);
    sourceComponent.SetToneMap(RenderToneMapMode::ACES_FITTED);
    sourceComponent.SetAtmosphereMultipleScattering(false);
    sourceComponent.SetEnabled(false);
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        sourceComponent.SaveJson(writer);
    }
    rapidjson::Document json;
    json.Parse(source.str().c_str());
    ASSERT_FALSE(json.HasParseError());
    ASSERT_TRUE(json.HasMember("elements"));
    auto &fields = json["elements"];
    ASSERT_TRUE(fields.HasMember("toneMap"));
    fields["toneMap"].SetUint(static_cast<uint32_t>(RenderToneMapMode::END));
    rapidjson::StringBuffer                    buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    json.Accept(writer);
    EnvironmentComponent environment;
    environment.SetExposure(3.f);
    environment.SetIntensity(4.f);
    environment.SetLensTransmittance(0.5f);
    std::stringstream text(buffer.GetString());
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    environment.LoadJson(reader);
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_EQ(environment.GetExposureMode(), RenderExposureMode::RELATIVE_STOPS);
    EXPECT_FLOAT_EQ(environment.GetExposure(), 3.f);
    EXPECT_FLOAT_EQ(environment.GetIntensity(), 4.f);
    EXPECT_FLOAT_EQ(environment.GetLensTransmittance(), 0.5f);
    EXPECT_EQ(environment.GetToneMap(), RenderToneMapMode::REINHARD);
    EXPECT_TRUE(environment.GetAtmosphereMultipleScattering());
    EXPECT_TRUE(environment.GetEnabled());
}

TEST(ScenePhysicalLightingJson, InvalidAtmosphereScatteringJsonPreservesLoadedEnvironment)
{
    EnvironmentComponent sourceComponent;
    sourceComponent.SetExposure(8.f);
    sourceComponent.SetIntensity(2.f);
    sourceComponent.SetAtmosphereMultipleScattering(true);
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        sourceComponent.SaveJson(writer);
    }
    rapidjson::Document json;
    json.Parse(source.str().c_str());
    ASSERT_FALSE(json.HasParseError());
    ASSERT_TRUE(json.HasMember("elements"));
    auto &fields = json["elements"];
    ASSERT_TRUE(fields.HasMember("atmosphereMultipleScattering"));
    fields["atmosphereMultipleScattering"].SetString("true");
    rapidjson::StringBuffer                    buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    json.Accept(writer);
    EnvironmentComponent environment;
    environment.SetExposure(3.f);
    environment.SetIntensity(4.f);
    environment.SetAtmosphereMultipleScattering(false);
    std::stringstream text(buffer.GetString());
    IStreamArchive    input(text);
    JsonInputArchive  reader(input);
    environment.LoadJson(reader);
    EXPECT_FALSE(reader.GetError().empty());
    EXPECT_FLOAT_EQ(environment.GetExposure(), 3.f);
    EXPECT_FLOAT_EQ(environment.GetIntensity(), 4.f);
    EXPECT_FALSE(environment.GetAtmosphereMultipleScattering());
}

TEST(ScenePhysicalLightingJson, InvalidMediumLightingJsonPreservesLoadedEnvironment)
{
    EnvironmentComponent sourceComponent;
    sourceComponent.SetExposure(8.f);
    sourceComponent.SetIntensity(2.f);
    sourceComponent.SetCloudMultipleScattering(true);
    sourceComponent.SetGroundAlbedo({0.2f, 0.3f, 0.4f});
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        sourceComponent.SaveJson(writer);
    }
    const std::pair<const char *, const char *> invalid[]{
        {"cloudMultipleScattering", "\"true\""},
        {"cloudMultipleScattering", "0"},
        {"cloudMultipleScattering", "1"},
        {"cloudMultipleScattering", "2"},
        {"cloudMultipleScattering", "-1"},
        {"cloudMultipleScattering", "4294967296"},
        {"cloudMultipleScattering", "18446744073709551615"},
        {"cloudMultipleScattering", "1.5"},
        {"groundAlbedo", "[\"gray\", 0.3, 0.4]"},
        {"groundAlbedo", "[0.2, \"gray\", 0.4]"},
        {"groundAlbedo", "[0.2, 0.3, \"gray\"]"},
        {"groundAlbedo", "[0.2, 1e100, 0.4]"},
        {"groundAlbedo", "\"gray\""},
        {"groundAlbedo", "0.5"},
        {"groundAlbedo", "{}"},
        {"groundAlbedo", "null"},
        {"groundAlbedo", "[]"},
        {"groundAlbedo", "[0.2]"},
        {"groundAlbedo", "[0.2, 0.3]"},
        {"groundAlbedo", "[0.2, 0.3, 0.4, 0.5]"},
        {"groundAlbedo", "[[0.2, 0.3, 0.4], 0.5, 0.6]"},
    };
    for (const auto &[name, value] : invalid) {
        SCOPED_TRACE(name);
        SCOPED_TRACE(value);
        rapidjson::Document json, replacement;
        json.Parse(source.str().c_str());
        replacement.Parse(value);
        ASSERT_FALSE(json.HasParseError());
        ASSERT_FALSE(replacement.HasParseError());
        auto &fields = json["elements"];
        ASSERT_TRUE(fields.HasMember(name));
        fields[name].CopyFrom(replacement, json.GetAllocator());
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        json.Accept(writer);
        EnvironmentComponent environment;
        environment.SetExposure(3.f);
        environment.SetIntensity(4.f);
        environment.SetCloudMultipleScattering(false);
        environment.SetGroundAlbedo({0.5f, 0.6f, 0.7f});
        std::stringstream text(buffer.GetString());
        IStreamArchive    input(text);
        JsonInputArchive  reader(input);
        environment.LoadJson(reader);
        EXPECT_FALSE(reader.GetError().empty());
        EXPECT_FLOAT_EQ(environment.GetExposure(), 3.f);
        EXPECT_FLOAT_EQ(environment.GetIntensity(), 4.f);
        EXPECT_FALSE(environment.GetCloudMultipleScattering());
        EXPECT_FLOAT_EQ(environment.GetGroundAlbedo().x, 0.5f);
        EXPECT_FLOAT_EQ(environment.GetGroundAlbedo().y, 0.6f);
        EXPECT_FLOAT_EQ(environment.GetGroundAlbedo().z, 0.7f);
    }
}

TEST(ScenePhysicalLightingJson, WorldCookDefaultsOnlyNewFieldsAndValidatesProvidedUnits)
{
    WorldPtr world = World::CreateWorld();
    auto    *actor = world->CreateActor("Lighting");
    actor->AddComponent<DirectLightComponent>()->SetUnit(RenderLightUnit::PHOTOMETRIC);
    auto *environment = actor->AddComponent<EnvironmentComponent>();
    environment->SetExposureMode(RenderExposureMode::EV100);
    environment->SetExposure(15);
    environment->SetLensTransmittance(0.78f);
    environment->SetToneMap(RenderToneMapMode::ACES_FITTED);
    environment->SetAtmosphereMultipleScattering(false);
    environment->SetCloudMultipleScattering(false);
    environment->SetGroundAlbedo({0.1f, 0.25f, 0.75f});
    std::stringstream source;
    OStreamArchive    output(source);
    {
        JsonOutputArchive writer(output);
        SaveWorldJson(*world, writer);
    }
    rapidjson::Document json;
    json.Parse(source.str().c_str());
    ASSERT_FALSE(json.HasParseError());
    const auto cook = [&](WorldAssetData &out, std::string &error) {
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        json.Accept(writer);
        std::stringstream text(buffer.GetString());
        IStreamArchive    input(text);
        return CookWorldJson(input, out, error);
    };
    WorldAssetData product;
    std::string    error;
    ASSERT_TRUE(cook(product, error)) << error;
    WorldPtr roundTrip;
    ASSERT_TRUE(InstantiateWorldAsset(product, roundTrip, error)) << error;
    auto *reopened = roundTrip->GetActorByUuid(actor->GetUuid());
    ASSERT_NE(reopened, nullptr);
    EXPECT_FLOAT_EQ(reopened->GetComponent<EnvironmentComponent>()->GetLensTransmittance(), 0.78f);
    EXPECT_EQ(reopened->GetComponent<EnvironmentComponent>()->GetToneMap(), RenderToneMapMode::ACES_FITTED);
    EXPECT_FALSE(reopened->GetComponent<EnvironmentComponent>()->GetAtmosphereMultipleScattering());
    EXPECT_FALSE(reopened->GetComponent<EnvironmentComponent>()->GetCloudMultipleScattering());
    EXPECT_FLOAT_EQ(reopened->GetComponent<EnvironmentComponent>()->GetGroundAlbedo().x, 0.1f);
    EXPECT_FLOAT_EQ(reopened->GetComponent<EnvironmentComponent>()->GetGroundAlbedo().y, 0.25f);
    EXPECT_FLOAT_EQ(reopened->GetComponent<EnvironmentComponent>()->GetGroundAlbedo().z, 0.75f);
    const auto retained = product.actors.front().uuid;
    for (auto &component : json["actors"][0]["components"].GetArray()) {
        auto &fields = component["data"]["elements"];
        for (const auto &[name, end] : {std::pair{"unit", static_cast<uint32_t>(RenderLightUnit::END)},
                                        std::pair{"exposureMode", static_cast<uint32_t>(RenderExposureMode::END)},
                                        std::pair{"toneMap", static_cast<uint32_t>(RenderToneMapMode::END)}}) {
            if (!fields.HasMember(name))
                continue;
            const auto original = fields[name].GetUint();
            fields[name].SetUint64(UINT64_MAX);
            EXPECT_FALSE(cook(product, error));
            EXPECT_EQ(product.actors.front().uuid, retained);
            fields[name].SetUint(end);
            EXPECT_FALSE(cook(product, error));
            fields[name].SetUint(original);
        }
    }
    for (auto &component : json["actors"][0]["components"].GetArray()) {
        auto &fields = component["data"]["elements"];
        fields.RemoveMember("unit");
        fields.RemoveMember("exposureMode");
        fields.RemoveMember("lensTransmittance");
        fields.RemoveMember("toneMap");
        fields.RemoveMember("atmosphereMultipleScattering");
        fields.RemoveMember("cloudMultipleScattering");
        fields.RemoveMember("groundAlbedo");
    }
    ASSERT_TRUE(cook(product, error)) << error;
    WorldPtr restored;
    ASSERT_TRUE(InstantiateWorldAsset(product, restored, error)) << error;
    auto *loaded = restored->GetActorByUuid(actor->GetUuid());
    ASSERT_NE(loaded, nullptr);
    EXPECT_EQ(loaded->GetComponent<DirectLightComponent>()->GetUnit(), RenderLightUnit::LEGACY_RELATIVE);
    EXPECT_EQ(loaded->GetComponent<EnvironmentComponent>()->GetExposureMode(), RenderExposureMode::RELATIVE_STOPS);
    EXPECT_FLOAT_EQ(loaded->GetComponent<EnvironmentComponent>()->GetLensTransmittance(), 0.65f);
    EXPECT_EQ(loaded->GetComponent<EnvironmentComponent>()->GetToneMap(), RenderToneMapMode::REINHARD);
    EXPECT_TRUE(loaded->GetComponent<EnvironmentComponent>()->GetAtmosphereMultipleScattering());
    EXPECT_TRUE(loaded->GetComponent<EnvironmentComponent>()->GetCloudMultipleScattering());
    for (uint32_t channel = 0; channel < 3; ++channel)
        EXPECT_FLOAT_EQ(loaded->GetComponent<EnvironmentComponent>()->GetGroundAlbedo()[channel], 0.f);
}
TEST_F(SceneBridgeTest, EnvironmentPendingReplacementAndDisableKeepOwnedVersions)
{
    auto      *component = world->CreateActor()->AddComponent<EnvironmentComponent>();
    const auto first = Uuid::CreateWithSeed(601), second = Uuid::CreateWithSeed(602);
    component->SetDiffuseIrradiance(first);
    bridge.SetWorld(world.Get());
    const auto sync = [&] {
        FramePacket packet;
        packet.sequence = ++sequence;
        EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        return packet;
    };
    source->pending = true;
    auto pending    = sync();
    ASSERT_EQ(pending.extensions.size(), 1u);
    EXPECT_TRUE(pending.extensions[0].resources.empty());
    source->pending = false;
    auto ready      = sync();
    ASSERT_EQ(Commands<ResourceCpuReady>(ready).size(), 1u);
    ASSERT_EQ(ready.extensions[0].resources.size(), 1u);
    EXPECT_EQ(ready.extensions[0].resources[0].product, first);
    EXPECT_FALSE(CreateSceneRenderFeature(Name("aurora.scene"))->Validate(ready.extensions[0]));
    EXPECT_TRUE(Commands<ResourceCpuReady>(sync()).empty());
    component->SetDiffuseIrradiance(second);
    auto replacement = sync();
    EXPECT_EQ(Commands<ResourceCpuReady>(replacement).size(), 1u);
    ASSERT_EQ(replacement.releasedResources.size(), 1u);
    EXPECT_EQ(replacement.releasedResources[0].product, first);
    EXPECT_EQ(ready.extensions[0].resources[0].product, first);
    component->SetEnabled(false);
    auto disabled = sync();
    EXPECT_TRUE(disabled.extensions[0].resources.empty());
    ASSERT_EQ(disabled.releasedResources.size(), 1u);
    EXPECT_EQ(disabled.releasedResources[0].product, second);
    world->CreateActor()->AddComponent<EnvironmentComponent>();
    EXPECT_EQ(sync().extensions.size(), 1u);
    EXPECT_FALSE(bridge.GetIssues().empty());
}

TEST_F(SceneBridgeTest, EnvironmentLightingEnableSurvivesAuthoredAndDynamicTransitions)
{
    auto *component = world->CreateActor()->AddComponent<EnvironmentComponent>();
    component->SetHdr(false);
    component->SetIntensity(3.f);
    bridge.SetWorld(world.Get());
    const auto image = Uuid::CreateWithSeed(603);
    for (const auto &[enabled, authored] : {std::pair{true, true}, {false, true}, {true, false}, {false, false}, {true, true}}) {
        SCOPED_TRACE(enabled);
        SCOPED_TRACE(authored);
        component->SetEnabled(enabled);
        component->SetDiffuseIrradiance(authored ? image : Uuid{});
        FramePacket packet;
        packet.sequence = ++sequence;
        ASSERT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        ASSERT_EQ(packet.extensions.size(), 1u);
        const auto       &payload = packet.extensions.front();
        SceneViewSettings expected;
        expected.environmentEnabled   = enabled ? 1u : 0u;
        expected.environmentIntensity = enabled ? 3.f : 0.f;
        SceneEnvironmentInputs inputs;
        if (enabled && authored) {
            ASSERT_EQ(payload.resources.size(), 1u);
            EXPECT_EQ(payload.resources.front().product, image);
            inputs[0] = payload.resources.front();
        } else {
            EXPECT_TRUE(payload.resources.empty());
        }
        EXPECT_EQ(payload.bytes, SceneViewInput(Name("aurora.scene"), {0, 1}, expected, inputs).bytes);
    }
}

TEST_F(SceneBridgeTest, InvalidEnvironmentEditsRetainAuthoringWithoutCachingGpuVersionsOrCrossingOwners)
{
    auto      *actor       = world->CreateActor();
    auto      *environment = actor->AddComponent<EnvironmentComponent>();
    const auto imageId     = Uuid::Create();
    environment->SetDiffuseIrradiance(imageId);
    environment->SetExposureMode(RenderExposureMode::EV100);
    environment->SetExposure(15.f);
    environment->SetLensTransmittance(0.78f);
    environment->SetToneMap(RenderToneMapMode::ACES_FITTED);
    environment->SetAtmosphereMultipleScattering(false);
    environment->SetCloudMultipleScattering(false);
    environment->SetGroundAlbedo({0.1f, 0.25f, 0.75f});
    bridge.SetWorld(world.Get());
    const auto sync = [&] {
        FramePacket packet;
        packet.sequence = ++sequence;
        EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        return packet;
    };
    const auto initial = sync();
    ASSERT_EQ(initial.extensions.size(), 1u);
    const auto              settings = initial.extensions.front().bytes;
    const SceneViewSettings expected{.hdr                          = 1,
                                     .exposure                     = 15.f,
                                     .exposureMode                 = RenderExposureMode::EV100,
                                     .lensTransmittance            = 0.78f,
                                     .toneMap                      = RenderToneMapMode::ACES_FITTED,
                                     .atmosphereMultipleScattering = 0,
                                     .cloudMultipleScattering      = 0,
                                     .groundAlbedo                 = {0.1f, 0.25f, 0.75f}};
    ASSERT_EQ(initial.extensions.front().resources.size(), 1u);
    SceneEnvironmentInputs images;
    images[0] = initial.extensions.front().resources.front();
    EXPECT_EQ(settings, SceneViewInput(Name("aurora.scene"), {0, 1}, expected, images).bytes);
    for (const auto lens : {0.f, 0.009f, 1.01f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
        environment->SetLensTransmittance(lens);
        const auto retained = sync();
        ASSERT_EQ(retained.extensions.size(), 1u);
        EXPECT_EQ(retained.extensions.front().bytes, settings);
        EXPECT_FALSE(bridge.GetIssues().empty());
    }
    environment->SetLensTransmittance(0.78f);
    for (uint32_t channel = 0; channel < 3; ++channel) {
        for (const float value : {-0.01f, 1.01f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
            auto albedo     = expected.groundAlbedo;
            albedo[channel] = value;
            environment->SetGroundAlbedo(albedo);
            const auto retained = sync();
            ASSERT_EQ(retained.extensions.size(), 1u);
            EXPECT_EQ(retained.extensions.front().bytes, settings);
            EXPECT_FALSE(bridge.GetIssues().empty());
        }
    }
    environment->SetGroundAlbedo(expected.groundAlbedo);
    for (const auto mode : {RenderToneMapMode::END, static_cast<RenderToneMapMode>(UINT32_MAX)}) {
        environment->SetToneMap(mode);
        const auto retained = sync();
        ASSERT_EQ(retained.extensions.size(), 1u);
        EXPECT_EQ(retained.extensions.front().bytes, settings);
        EXPECT_FALSE(bridge.GetIssues().empty());
    }
    environment->SetToneMap(RenderToneMapMode::ACES_FITTED);
    environment->SetExposure(33.f);
    environment->SetDiffuseIrradiance(Uuid::Create());
    source->imageRevision = 2;
    auto retained         = sync();
    ASSERT_EQ(retained.extensions.size(), 1u);
    ASSERT_EQ(retained.extensions.front().resources.size(), 1u);
    EXPECT_EQ(retained.extensions.front().resources.front().product, imageId);
    EXPECT_EQ(retained.extensions.front().resources.front().revision, 2u);
    EXPECT_EQ(retained.extensions.front().bytes, settings);
    EXPECT_FALSE(bridge.GetIssues().empty());
    environment->SetExposure(15.f);
    environment->SetExposureMode(RenderExposureMode::END);
    retained = sync();
    ASSERT_EQ(retained.extensions.size(), 1u);
    EXPECT_EQ(retained.extensions.front().bytes, settings);
    EXPECT_FALSE(bridge.GetIssues().empty());
    environment->SetExposureMode(RenderExposureMode::EV100);
    environment->SetHdr(false);
    retained = sync();
    ASSERT_EQ(retained.extensions.size(), 1u);
    EXPECT_EQ(retained.extensions.front().bytes, settings);
    EXPECT_FALSE(bridge.GetIssues().empty());
    auto *otherActor = world->CreateActor();
    auto *conflict   = otherActor->AddComponent<EnvironmentComponent>();
    conflict->SetExposureMode(RenderExposureMode::EV100);
    conflict->SetHdr(false);
    EXPECT_EQ(sync().extensions.size(), 1u);
    EXPECT_FALSE(bridge.GetIssues().empty());
    actor->RemoveComponent<EnvironmentComponent>();
    EXPECT_TRUE(sync().extensions.empty());
    otherActor->RemoveComponent<EnvironmentComponent>();
    EXPECT_TRUE(sync().extensions.empty());
    environment = actor->AddComponent<EnvironmentComponent>();
    environment->SetExposureMode(RenderExposureMode::EV100);
    environment->SetExposure(15.f);
    ASSERT_EQ(sync().extensions.size(), 1u);
    WorldPtr another = World::CreateWorld();
    auto    *invalid = another->CreateActor()->AddComponent<EnvironmentComponent>();
    invalid->SetExposureMode(RenderExposureMode::EV100);
    invalid->SetHdr(false);
    bridge.SetWorld(another.Get());
    EXPECT_TRUE(sync().extensions.empty());
    bridge.SetWorld(world.Get());
    ASSERT_EQ(sync().extensions.size(), 1u);
    world->Reset();
    invalid = world->CreateActor()->AddComponent<EnvironmentComponent>();
    invalid->SetExposureMode(RenderExposureMode::EV100);
    invalid->SetHdr(false);
    EXPECT_TRUE(sync().extensions.empty());
}

TEST_F(SceneBridgeTest, InitialInvalidGroundAlbedoNeverPublishesSceneSettings)
{
    auto *environment = world->CreateActor()->AddComponent<EnvironmentComponent>();
    bridge.SetWorld(world.Get());
    const auto sync = [&] {
        FramePacket packet;
        packet.sequence = ++sequence;
        EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        return packet;
    };
    environment->SetCloudMultipleScattering(false);
    environment->SetGroundAlbedo({0.f, 1.01f, 0.f});
    EXPECT_TRUE(sync().extensions.empty());
    EXPECT_FALSE(bridge.GetIssues().empty());
    environment->SetGroundAlbedo({0.f, 0.5f, 1.f});
    const auto valid = sync();
    ASSERT_EQ(valid.extensions.size(), 1u);
    const SceneViewSettings expected{.hdr = 1, .cloudMultipleScattering = 0, .groundAlbedo = {0.f, 0.5f, 1.f}};
    EXPECT_EQ(valid.extensions.front().bytes, SceneViewInput(Name("aurora.scene"), {0, 1}, expected).bytes);
}

TEST_F(SceneBridgeTest, EnvironmentPostProcessSettingsEmitValidatedExtension)
{
    auto *environment = world->CreateActor()->AddComponent<EnvironmentComponent>();
    bridge.SetWorld(world.Get());
    const auto sync = [&] {
        FramePacket packet;
        packet.sequence = ++sequence;
        EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
        return packet;
    };
    EXPECT_EQ(sync().extensions.size(), 1u);

    ScenePostProcessSettings post;
    post.gtao.enabled   = true;
    post.gtao.radius    = 2.5f;
    post.gtao.intensity = 0.75f;
    post.ssr.enabled    = true;
    post.ssr.intensity  = 0.6f;
    EXPECT_TRUE(environment->SetPostProcessSettings(post));

    const auto enabled = sync();
    ASSERT_EQ(enabled.extensions.size(), 2u);
    EXPECT_EQ(enabled.extensions[1].bytes, ScenePostProcessInput(Name("aurora.scene"), {0, 1}, post).bytes);

    ScenePostProcessSettings invalid = post;
    invalid.gtao.directions          = 0u;
    EXPECT_FALSE(environment->SetPostProcessSettings(invalid));

    EXPECT_TRUE(environment->SetHdr(false));
    EXPECT_EQ(sync().extensions.size(), 1u);
}

TEST(SceneMeshConversion, SharedSectionsValidateIndicesAndOwnedBacking)
{
    Asset<Mesh> asset;
    asset.SetUuid(ScenePrimitiveId(ScenePrimitive::CUBE));
    asset.Data()           = ScenePrimitiveMesh(ScenePrimitive::CUBE);
    asset.Data().subMeshes = {{0, 18, 0}, {18, 18, 1}};
    const auto result      = ConvertSceneMesh(asset, {API::VULKAN, 5});
    ASSERT_TRUE(std::holds_alternative<RenderResourcePayload>(result));
    const auto &payload = std::get<RenderResourcePayload>(result);
    ASSERT_TRUE(payload.mesh);
    ASSERT_EQ(payload.mesh->lods.size(), 1u);
    ASSERT_EQ(payload.mesh->lods[0].sections.size(), 2u);
    EXPECT_EQ(payload.mesh->lods[0].sections[1].firstIndex, 18u);
    asset.Data().indexData[0] = 255;
    EXPECT_TRUE(std::holds_alternative<RendererError>(ConvertSceneMesh(asset, {API::VULKAN, 5})));
    EXPECT_NE(payload.bytes[payload.mesh->lods[0].offset], 255);
}

TEST(SceneMeshConversion, UvChannelsMapToShaderTexcoordsWithoutChangingAssetSemantics)
{
    constexpr std::array channels{VertexSemantic::UV1, VertexSemantic::UV2, VertexSemantic::UV3, VertexSemantic::UV4};
    Asset<Mesh>          asset;
    asset.SetUuid(Uuid::Create());
    auto &data           = asset.Data();
    data                 = ScenePrimitiveMesh(ScenePrimitive::CUBE);
    const auto positions = data.vertexData;
    data.vertexStride    = 24 + 4 * 8;
    data.vertexSize      = uint64_t(data.vertexCount) * data.vertexStride;
    data.vertexData.resize(data.vertexSize);
    data.attributes.push_back({uint8_t(VertexSemantic::NORMAL), 0, 0, uint32_t(Format::F_RGB32), 12});
    for (uint32_t channel = 0; channel < channels.size(); ++channel)
        data.attributes.push_back({uint8_t(channels[channel]), 0, 0, uint32_t(Format::F_RG32), 24 + channel * 8});
    for (uint32_t i = 0; i < data.vertexCount; ++i) {
        auto *vertex = data.vertexData.data() + size_t(i) * data.vertexStride;
        std::memset(vertex, 0, data.vertexStride);
        std::memcpy(vertex, positions.data() + size_t(i) * sizeof(Vector3), sizeof(Vector3));
        const Vector3 normal{0, 1, 0};
        std::memcpy(vertex + 12, &normal, sizeof(normal));
        for (uint32_t channel = 0; channel < channels.size(); ++channel) {
            const Vector2 uv{float(channel), float(i)};
            std::memcpy(vertex + 24 + channel * 8, &uv, sizeof(uv));
        }
    }
    const auto result = ConvertSceneMesh(asset, {API::VULKAN, 9});
    ASSERT_TRUE(std::holds_alternative<RenderResourcePayload>(result));
    const auto &payload = std::get<RenderResourcePayload>(result);
    ASSERT_TRUE(payload.mesh);
    ASSERT_EQ(payload.mesh->attributes.size(), 6u);
    EXPECT_EQ(payload.mesh->attributes[0].semantic, "POSITION");
    EXPECT_EQ(payload.mesh->attributes[1].semantic, "NORMAL");
    const auto mask = RenderVertexMask(payload.mesh->streams, payload.mesh->attributes);
    EXPECT_TRUE(mask.Test(VertexSemantic::POSITION));
    EXPECT_TRUE(mask.Test(VertexSemantic::NORMAL));
    for (uint32_t channel = 0; channel < channels.size(); ++channel) {
        const auto &attribute = payload.mesh->attributes[channel + 2];
        EXPECT_EQ(attribute.semantic, "TEXCOORD");
        EXPECT_EQ(attribute.semanticIndex, channel);
        EXPECT_EQ(attribute.format, Format::F_RG32);
        EXPECT_EQ(attribute.offset, 24 + channel * 8);
        EXPECT_TRUE(mask.Test(channels[channel]));
        EXPECT_EQ(data.attributes[channel + 2].semantic, uint8_t(channels[channel]));
        EXPECT_EQ(data.attributes[channel + 2].semanticIndex, 0u);
    }
    EXPECT_STREQ(VertexSemanticName(VertexSemantic::UV1), "UV1");
    const auto retainedBytes = payload.bytes;
    for (uint32_t channel = 0; channel < channels.size(); ++channel) {
        for (const uint8_t index : {uint8_t{1}, uint8_t{255}}) {
            data.attributes[channel + 2].semanticIndex = index;
            const auto rejected                        = ConvertSceneMesh(asset, {API::VULKAN, 9});
            ASSERT_TRUE(std::holds_alternative<RendererError>(rejected));
            EXPECT_EQ(std::get<RendererError>(rejected).code, RendererErrorCode::INVALID_ARGUMENT);
            EXPECT_EQ(payload.bytes, retainedBytes);
            EXPECT_EQ(payload.mesh->attributes[channel + 2].semanticIndex, channel);
        }
        data.attributes[channel + 2].semanticIndex = 0;
    }
}

TEST_F(SceneBridgeTest, BusyAndRejectedKeepTheSameOwnedSnapshot)
{
    struct Recorder final : IRenderer {
        PacketSubmitStatus           next = PacketSubmitStatus::BUSY;
        std::unique_ptr<FramePacket> accepted;
        PacketSubmitResult           TrySubmit(std::unique_ptr<FramePacket> &packet) override
        {
            if (next == PacketSubmitStatus::ACCEPTED)
                accepted = std::move(packet);
            return {next, {RendererErrorCode::NOT_READY, "recording fixture"}};
        }
        size_t PollEvents(std::span<RendererEvent>) override
        {
            return 0;
        }
        RendererState GetState() const override
        {
            return RendererState::RUNNING;
        }
        RendererInfo GetInfo() const override
        {
            return {API::VULKAN, 7};
        }
        void RequestShutdown() override
        {
        }
    } renderer;
    auto *actor = MeshActor();
    bridge.SetWorld(world.Get());
    auto        packet   = std::make_unique<FramePacket>(Sync());
    const auto *identity = packet.get();
    EXPECT_EQ(renderer.TrySubmit(packet).status, PacketSubmitStatus::BUSY);
    EXPECT_EQ(packet.get(), identity);
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({9, 0, 0});
    renderer.next = PacketSubmitStatus::REJECTED;
    EXPECT_EQ(renderer.TrySubmit(packet).status, PacketSubmitStatus::REJECTED);
    EXPECT_EQ(packet.get(), identity);
    EXPECT_EQ(Commands<CreateRenderEntity>(*packet).front().world.v[12], 0);
    renderer.next = PacketSubmitStatus::ACCEPTED;
    EXPECT_EQ(renderer.TrySubmit(packet).status, PacketSubmitStatus::ACCEPTED);
    EXPECT_FALSE(packet);
    const auto updates = Commands<SetRenderTransform>(Sync());
    ASSERT_EQ(updates.size(), 1u);
    EXPECT_EQ(updates.front().world.v[12], 9);
}

TEST(SceneMeshConversion, PendingAndWrongTypeAssetsReturnExplicitly)
{
    auto pending = std::make_shared<Asset<Mesh>>();
    pending->SetType(Name(AssetTraits<Mesh>::ASSET_TYPE.data()));
    auto source = CreateTestSceneAssetSource({}, [pending](const Uuid &) { return pending; });
    EXPECT_TRUE(std::holds_alternative<std::monostate>(source->ResolveMesh(Uuid::CreateWithSeed(111), {}, {API::VULKAN, 1})));
    auto wrong = std::make_shared<Asset<Material>>();
    wrong->SetType(Name(AssetTraits<Material>::ASSET_TYPE.data()));
    source = CreateTestSceneAssetSource({}, [wrong](const Uuid &) { return wrong; });
    EXPECT_TRUE(std::holds_alternative<RendererError>(source->ResolveMesh(Uuid::CreateWithSeed(111), {}, {API::VULKAN, 1})));
}

TEST_F(SceneBridgeTest, OwnedGeometrySnapshotTracksParentsAndSurvivesWorldRetirement)
{
    auto *parent = world->CreateActor();
    auto *actor  = MeshActor();
    actor->GetComponent<TransformComponent>()->SetParentPreserveLocal(parent->GetComponent<TransformComponent>());
    bridge.EnableGeometrySnapshots(true);
    bridge.SetWorld(world.Get());
    Sync();
    const auto first = bridge.GeometrySnapshot();
    ASSERT_TRUE(first);
    ASSERT_EQ(first->instances.size(), 1u);
    EXPECT_EQ(first->instances[0].actor, actor->GetUuid());
    EXPECT_EQ(first->instances[0].state, SceneGeometryState::READY);
    ASSERT_TRUE(first->instances[0].resources);
    Sync();
    EXPECT_EQ(bridge.GeometrySnapshot()->revision, first->revision);
    EXPECT_EQ(bridge.GeometrySnapshot(), first);
    parent->GetComponent<TransformComponent>()->SetLocalTranslation({2, 3, 4});
    Sync();
    EXPECT_GT(bridge.GeometrySnapshot()->revision, first->revision);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].world.v[12], 2);
    EXPECT_EQ(bridge.GeometrySnapshot()->baseVersion, first->version);
    EXPECT_EQ(bridge.GeometrySnapshot()->changed.size(), 1u);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].generation, first->instances[0].generation);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].geometryRevision, first->instances[0].geometryRevision);
    EXPECT_GT(bridge.GeometrySnapshot()->instances[0].transformRevision, first->instances[0].transformRevision);
    EXPECT_EQ(first->instances[0].world.v[12], 0);
    bridge.SetWorld(nullptr);
    world.Reset(nullptr);
    EXPECT_FALSE(bridge.GeometrySnapshot());
    EXPECT_EQ(first->instances[0].resources->payloads[0]->bytes.size(), 4u);
}

TEST_F(SceneBridgeTest, PendingReadinessDoesNotInvalidateUnchangedClickContext)
{
    MeshActor();
    source->pending = true;
    bridge.EnableGeometrySnapshots(true);
    bridge.SetWorld(world.Get());
    Sync();
    const auto pending = bridge.GeometrySnapshot();
    ASSERT_EQ(pending->instances.size(), 1u);
    EXPECT_EQ(pending->instances[0].state, SceneGeometryState::PENDING);
    source->pending = false;
    Sync();
    EXPECT_EQ(bridge.GeometrySnapshot()->revision, pending->revision);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].state, SceneGeometryState::READY);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].geometryRevision, pending->instances[0].geometryRevision);
    EXPECT_GT(bridge.GeometrySnapshot()->instances[0].readinessRevision, pending->instances[0].readinessRevision);
}

TEST(SceneMeshConversion, ExplicitInvalidationReloadsOwnedAssetSource)
{
    int  loads   = 0;
    auto pending = std::make_shared<Asset<Mesh>>();
    pending->SetType(Name(AssetTraits<Mesh>::ASSET_TYPE.data()));
    auto       source = CreateTestSceneAssetSource({}, [&](const Uuid &) {
        ++loads;
        return pending;
    });
    const auto id     = Uuid::CreateWithSeed(700);
    source->ResolveMesh(id, {}, {API::VULKAN, 1});
    source->ResolveMesh(id, {}, {API::VULKAN, 1});
    EXPECT_EQ(loads, 1);
    const auto revision = source->Revision();
    EXPECT_TRUE(source->Invalidate(id));
    EXPECT_GT(source->Revision(), revision);
    source->ResolveMesh(id, {}, {API::VULKAN, 1});
    EXPECT_EQ(loads, 2);
    AsseEvent::BroadCast(id, &IAssetEvent::OnAssetReload);
    source->ResolveMesh(id, {}, {API::VULKAN, 1});
    EXPECT_EQ(loads, 3);
}

TEST_F(SceneBridgeTest, HighlightMappingUsesLiveIdentityAndSurfaceContract)
{
    source->staticOpaque          = true;
    auto                   *actor = MeshActor();
    const std::vector<Uuid> ids{actor->GetUuid()};
    bridge.SetWorld(world.Get());
    bridge.EnableGeometrySnapshots(true);
    const auto packet  = Sync();
    const auto created = Commands<CreateRenderEntity>(packet);
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(bridge.Entities(ids, true), (std::vector<RenderEntityRef>{created.front().id}));
    source->staticOpaque = false;
    Sync();
    EXPECT_TRUE(bridge.Entities(ids, true).empty());
    EXPECT_EQ(bridge.Entities(ids).size(), 1u);
    actor->AddComponent<DirectLightComponent>();
    source->staticOpaque = true;
    Sync();
    EXPECT_EQ(bridge.Entities(ids).size(), 2u);
    EXPECT_EQ(bridge.Entities(ids, true), (std::vector<RenderEntityRef>{created.front().id}));
    bridge.SetWorld(nullptr);
    EXPECT_TRUE(bridge.Entities(ids).empty());
}

TEST(SceneMeshConversion, SkinInputsValidateIntegerSlotsWeightsAndBounds)
{
    Asset<Mesh> asset;
    asset.SetUuid(Uuid::Create());
    auto &data           = asset.Data();
    data                 = ScenePrimitiveMesh(ScenePrimitive::CUBE);
    const auto positions = data.vertexData;
    data.skinInput       = {123, {"root"}};
    data.slotBounds      = {{true, data.bounds.ToAABB()}};
    data.vertexStride    = 32;
    data.vertexSize      = size_t(data.vertexCount) * data.vertexStride;
    data.vertexData.resize(data.vertexSize);
    data.attributes.push_back({uint8_t(VertexSemantic::JOINTS), 0, 0, uint32_t(Format::U_RGBA8), 12});
    data.attributes.push_back({uint8_t(VertexSemantic::WEIGHTS), 0, 0, uint32_t(Format::F_RGBA32), 16});
    for (uint32_t i = 0; i < data.vertexCount; ++i) {
        auto *vertex = data.vertexData.data() + size_t(i) * data.vertexStride;
        std::memset(vertex, 0, data.vertexStride);
        std::memcpy(vertex, positions.data() + size_t(i) * sizeof(Vector3), sizeof(Vector3));
        const float weight = 1.f;
        std::memcpy(vertex + 16, &weight, sizeof(weight));
    }
    const auto good = ConvertSceneMesh(asset, {API::VULKAN, 9});
    ASSERT_TRUE(std::holds_alternative<RenderResourcePayload>(good));
    const auto &payload = std::get<RenderResourcePayload>(good);
    EXPECT_EQ(payload.mesh->attributes[1].format, Format::U_RGBA8);
    EXPECT_EQ(payload.mesh->attributes[0].semantic, "POSITION");
    EXPECT_EQ(payload.mesh->attributes[1].semantic, "JOINTS");
    EXPECT_EQ(payload.mesh->attributes[2].semantic, "WEIGHTS");
    for (const auto &attribute : payload.mesh->attributes)
        EXPECT_EQ(attribute.semanticIndex, 0u);
    data.vertexData[12] = 1;
    EXPECT_TRUE(std::holds_alternative<RendererError>(ConvertSceneMesh(asset, {API::VULKAN, 9})));
    data.vertexData[12] = 0;
    float weight        = -1.f;
    std::memcpy(data.vertexData.data() + 16, &weight, sizeof(weight));
    EXPECT_TRUE(std::holds_alternative<RendererError>(ConvertSceneMesh(asset, {API::VULKAN, 9})));
    weight = 1.f;
    std::memcpy(data.vertexData.data() + 16, &weight, sizeof(weight));
    data.slotBounds[0].bounds = {{0, 0, 0}, {0, 0, 0}};
    EXPECT_TRUE(std::holds_alternative<RendererError>(ConvertSceneMesh(asset, {API::VULKAN, 9})));
    EXPECT_EQ(payload.bytes[12], 0);
}

TEST_F(SceneBridgeTest, SkeletalReferencePoseOwnsTupleAndFailedReloadFreezesIt)
{
    auto                           *actor     = world->CreateActor();
    auto                           *component = actor->AddComponent<SkeletalMeshComponent>();
    const SkeletalMeshComponentData config{Uuid::Create(), Uuid::Create(), Uuid::Create()};
    component->SetConfig(config);
    auto ready                   = std::make_shared<SceneSkeletalResources>();
    ready->geometry              = std::get<std::shared_ptr<const SceneMeshResources>>(source->ResolveMesh(config.mesh, {}, {API::VULKAN, 7}));
    auto binding                 = std::make_shared<ResolvedSkinBinding>();
    binding->key                 = {config.mesh, config.skin, config.skeleton, 1, 1, 1, 123, Uuid::Create(), Uuid::Create(), Uuid::Create()};
    binding->targetBoneCount     = 1;
    binding->slotToBone          = {0};
    binding->inverseBindMatrices = {Matrix4::Identity()};
    ready->binding               = binding;
    ready->skeleton              = {config.skeleton, binding->key.skeletonGeneration, 1, 123};
    ready->referenceModels       = {Matrix4::Identity()};
    ready->slotBounds            = {{true, {{-1, -1, -1}, {1, 1, 1}}}};
    source->skeletal             = ready;
    bridge.SetWorld(world.Get());
    bridge.EnableGeometrySnapshots(true);
    const auto first   = Sync();
    const auto created = Commands<CreateRenderEntity>(first);
    ASSERT_EQ(created.size(), 1u);
    const auto retained = created[0].skinning;
    ASSERT_NE(retained, nullptr);
    ASSERT_EQ(retained->matrices.size(), 2u);
    EXPECT_EQ(retained->binding, binding->key);
    const auto snapshot = bridge.GeometrySnapshot();
    ASSERT_EQ(snapshot->instances.size(), 1u);
    EXPECT_EQ(snapshot->instances[0].state, SceneGeometryState::UNSUPPORTED);
    EXPECT_TRUE(bridge.Entities(std::array{actor->GetUuid()}, true).empty());
    EXPECT_TRUE(Sync().commands.empty());
    source->pending = true;
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({5, 0, 0});
    const auto pending = Sync();
    EXPECT_TRUE(Commands<SetRenderTransform>(pending).empty());
    EXPECT_TRUE(Commands<SetRenderSkinning>(pending).empty());
    EXPECT_FALSE(bridge.GetIssues().empty());
    EXPECT_FLOAT_EQ(bridge.GeometrySnapshot()->instances[0].world[3].x, 0.f);
    component->SetSkinUuid(Uuid::Create());
    const auto changed = Sync();
    EXPECT_EQ(Commands<DestroyRenderEntity>(changed).size(), 1u);
    EXPECT_TRUE(Commands<CreateRenderEntity>(changed).empty());
    EXPECT_EQ(retained->binding.skin, config.skin);
    std::stringstream stream;
    StreamArchive     storage(stream);
    {
        JsonOutputArchive output(storage);
        component->SaveJson(output);
    }
    SkeletalMeshComponent restored;
    JsonInputArchive      input(storage);
    restored.LoadJson(input);
    EXPECT_EQ(restored.GetData(), component->GetData());
}

namespace {
    class PoseSource final : public ISkeletalPoseSource {
    public:
        PoseSource()
        {
            Interface<ISkeletalPoseSource>::Get()->Register(*this);
        }
        ~PoseSource() override
        {
            if (Interface<ISkeletalPoseSource>::Get()->GetApi() == this) {
                Interface<ISkeletalPoseSource>::Get()->UnRegister();
            }
        }
        SkeletalPoseResult Describe(const void *, const Uuid &) const override
        {
            return pose;
        }
        SkeletalPoseResult Query(const SkeletalPoseIdentity &, const SkeletalRigVersion &) const override
        {
            return pose;
        }
        SkeletalPoseResult pose;
    };

    Actor *PrepareContributedSkeleton(World &world, const std::shared_ptr<Source> &source, PoseSource &poses)
    {
        auto                     *actor = world.CreateActor();
        SkeletalMeshComponentData config{Uuid::Create(), Uuid::Create(), Uuid::Create()};
        config.pose = SkeletalPoseMode::SameActorAnimation;
        actor->AddComponent<SkeletalMeshComponent>()->SetConfig(config);
        const auto ready             = std::make_shared<SceneSkeletalResources>();
        ready->geometry              = std::get<std::shared_ptr<const SceneMeshResources>>(source->ResolveMesh(config.mesh, {}, {API::VULKAN, 7}));
        const auto binding           = std::make_shared<ResolvedSkinBinding>();
        binding->key                 = {config.mesh, config.skin, config.skeleton, 1, 1, 1, 123, Uuid::Create(), Uuid::Create(), Uuid::Create()};
        binding->targetBoneCount     = 2;
        binding->slotToBone          = {1, 0};
        Matrix4 scaled               = Matrix4::Identity();
        scaled[0].x                  = 2.f;
        scaled[1].y                  = 3.f;
        scaled[2].z                  = 4.f;
        Matrix4 rotated              = Matrix4::Identity();
        rotated[0]                   = {0.f, 1.f, 0.f, 0.f};
        rotated[1]                   = {-1.f, 0.f, 0.f, 0.f};
        binding->inverseBindMatrices = {scaled, rotated};
        ready->binding               = binding;
        ready->skeleton              = {config.skeleton, binding->key.skeletonGeneration, 1, 123};
        ready->referenceModels       = {Matrix4::Identity(), Matrix4::Identity()};
        ready->slotBounds            = {{true, {{-1, -1, -1}, {1, 1, 1}}}, {true, {{-1, -1, -1}, {1, 1, 1}}}};
        source->skeletal             = ready;
        poses.pose.state             = SkeletalPoseState::Ready;
        poses.pose.instance          = {&world, world.GetRuntimeId(), actor->GetUuid(), Uuid::Create()};
        poses.pose.skeleton          = ready->skeleton;
        poses.pose.revision          = 1;
        poses.pose.models            = ready->referenceModels;
        return actor;
    }
} // namespace

TEST_F(SceneBridgeTest, PendingAnimationStartupDefersEntityUntilReadyWithoutIssue)
{
    PoseSource poses;
    PrepareContributedSkeleton(*world, source, poses);
    const auto ready    = poses.pose;
    poses.pose.state    = SkeletalPoseState::Pending;
    poses.pose.skeleton = {};
    poses.pose.revision = 0;
    poses.pose.models.clear();
    bridge.SetWorld(world.Get());
    EXPECT_TRUE(Commands<CreateRenderEntity>(Sync()).empty());
    EXPECT_TRUE(bridge.GetIssues().empty());
    poses.pose         = ready;
    const auto created = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(created[0].skinning->poseRevision, ready.revision);
    EXPECT_TRUE(bridge.GetIssues().empty());
}

TEST_F(SceneBridgeTest, PendingAnimationRetainsWholeTupleAndTransformUntilReady)
{
    PoseSource poses;
    auto      *actor = PrepareContributedSkeleton(*world, source, poses);
    bridge.SetWorld(world.Get());
    bridge.EnableGeometrySnapshots(true);
    const auto created = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(created.size(), 1u);
    const auto retained          = created[0].skinning;
    const auto readyPose         = poses.pose;
    const auto originalResources = source->skeletal;
    auto       candidate         = std::make_shared<SceneSkeletalResources>(*source->skeletal);
    candidate->geometry          = std::make_shared<SceneMeshResources>(*candidate->geometry);
    auto binding                 = std::make_shared<ResolvedSkinBinding>(*candidate->binding);
    ++binding->key.skinRevision;
    candidate->binding = binding;
    source->skeletal   = candidate;
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({5, 0, 0});
    poses.pose.state    = SkeletalPoseState::Pending;
    poses.pose.skeleton = {};
    poses.pose.revision = 0;
    poses.pose.models.clear();
    const auto pending = Sync();
    EXPECT_TRUE(Commands<SetRenderTransform>(pending).empty());
    EXPECT_TRUE(Commands<SetRenderSkinning>(pending).empty());
    EXPECT_TRUE(Commands<DestroyRenderEntity>(pending).empty());
    EXPECT_TRUE(bridge.GetIssues().empty());
    ASSERT_EQ(bridge.GeometrySnapshot()->instances.size(), 1u);
    EXPECT_FLOAT_EQ(bridge.GeometrySnapshot()->instances[0].world[3].x, 0.f);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].resources, originalResources->geometry);
    EXPECT_EQ(retained->binding.skinRevision + 1, binding->key.skinRevision);
    poses.pose = readyPose;
    ++poses.pose.revision;
    const auto resumed     = Sync();
    const auto transforms  = Commands<SetRenderTransform>(resumed);
    const auto skinUpdates = Commands<SetRenderSkinning>(resumed);
    ASSERT_EQ(transforms.size(), 1u);
    ASSERT_EQ(skinUpdates.size(), 1u);
    EXPECT_FLOAT_EQ(transforms[0].world[3].x, 5.f);
    EXPECT_EQ(skinUpdates[0].skinning->binding, binding->key);
    EXPECT_NE(skinUpdates[0].skinning, retained);
    EXPECT_EQ(bridge.GeometrySnapshot()->instances[0].resources, candidate->geometry);
    EXPECT_TRUE(bridge.GetIssues().empty());
}

TEST_F(SceneBridgeTest, AnimationErrorReadyRigMismatchAndInvalidPendingIdentityRemainIssues)
{
    PoseSource poses;
    PrepareContributedSkeleton(*world, source, poses);
    const auto ready = poses.pose;
    bridge.SetWorld(world.Get());
    for (uint32_t failure = 0; failure < 3; ++failure) {
        poses.pose = ready;
        if (failure == 0) {
            poses.pose.state      = SkeletalPoseState::Error;
            poses.pose.diagnostic = "Animation source failed";
        } else if (failure == 1) {
            poses.pose.skeleton.generation = Uuid::Create();
        } else {
            poses.pose.state               = SkeletalPoseState::Pending;
            poses.pose.instance.worldEpoch = Uuid::Create();
        }
        EXPECT_TRUE(Commands<CreateRenderEntity>(Sync()).empty());
        EXPECT_FALSE(bridge.GetIssues().empty());
    }
    poses.pose = ready;
    EXPECT_EQ(Commands<CreateRenderEntity>(Sync()).size(), 1u);
    EXPECT_TRUE(bridge.GetIssues().empty());
}

TEST_F(SceneBridgeTest, ModelNormalsFollowSkinSlotMappingAndInverseBindThenFallback)
{
    PoseSource poses;
    PrepareContributedSkeleton(*world, source, poses);
    Matrix4 gradient        = Matrix4::Identity();
    gradient[0]             = {0.f, 2.f, 0.f, 0.f};
    gradient[1]             = {-3.f, 0.f, 0.f, 0.f};
    gradient[2].z           = 4.f;
    Matrix4 other           = Matrix4::Identity();
    other[0].x              = 0.5f;
    other[1].y              = 2.f;
    other[2].z              = 3.f;
    poses.pose.modelNormals = {other.InverseTranspose(), gradient.InverseTranspose()};
    bridge.SetWorld(world.Get());
    const auto created = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(created.size(), 1u);
    const auto published = created[0].skinning;
    ASSERT_EQ(published->matrices.size(), 4u);
    const auto   &binding        = *source->skeletal->binding;
    const Matrix4 expectedFirst  = (gradient * binding.inverseBindMatrices[0]).InverseTranspose();
    const Matrix4 expectedSecond = (other * binding.inverseBindMatrices[1]).InverseTranspose();
    for (uint32_t i = 0; i < 16; ++i) {
        EXPECT_NEAR(published->matrices[1].v[i], expectedFirst.v[i], 0.00001f);
        EXPECT_NEAR(published->matrices[3].v[i], expectedSecond.v[i], 0.00001f);
    }
    poses.pose.modelNormals.clear();
    ++poses.pose.revision;
    const auto updates = Commands<SetRenderSkinning>(Sync());
    ASSERT_EQ(updates.size(), 1u);
    const auto fallback = updates[0].skinning;
    for (size_t slot = 0; slot < binding.slotToBone.size(); ++slot) {
        const auto normal = fallback->matrices[slot * 2].InverseTranspose();
        for (uint32_t i = 0; i < 16; ++i) {
            EXPECT_NEAR(fallback->matrices[slot * 2 + 1].v[i], normal.v[i], 0.00001f);
        }
    }
    EXPECT_NE(published, fallback);
}

TEST_F(SceneBridgeTest, InvalidNormalCountValuesAndInvertibilityRetainWholeCandidate)
{
    PoseSource poses;
    auto      *actor        = PrepareContributedSkeleton(*world, source, poses);
    poses.pose.modelNormals = {Matrix4::Identity(), Matrix4::Identity()};
    bridge.SetWorld(world.Get());
    bridge.EnableGeometrySnapshots(true);
    const auto created = Commands<CreateRenderEntity>(Sync());
    ASSERT_EQ(created.size(), 1u);
    const auto retained = created[0].skinning;
    actor->GetComponent<TransformComponent>()->SetLocalTranslation({5, 0, 0});
    for (uint32_t failure = 0; failure < 3; ++failure) {
        poses.pose.modelNormals = {Matrix4::Identity(), Matrix4::Identity()};
        if (failure == 0) {
            poses.pose.modelNormals.pop_back();
        } else if (failure == 1) {
            poses.pose.modelNormals[1][0].x = std::numeric_limits<float>::quiet_NaN();
        } else {
            poses.pose.modelNormals[0][0].x = 0.f;
        }
        ++poses.pose.revision;
        const auto failed = Sync();
        EXPECT_TRUE(Commands<SetRenderTransform>(failed).empty());
        EXPECT_TRUE(Commands<SetRenderSkinning>(failed).empty());
        EXPECT_FALSE(bridge.GetIssues().empty());
        EXPECT_FLOAT_EQ(bridge.GeometrySnapshot()->instances[0].world[3].x, 0.f);
    }
    poses.pose.modelNormals = {Matrix4::Identity(), Matrix4::Identity()};
    ++poses.pose.revision;
    const auto recovered   = Sync();
    const auto transforms  = Commands<SetRenderTransform>(recovered);
    const auto skinUpdates = Commands<SetRenderSkinning>(recovered);
    ASSERT_EQ(transforms.size(), 1u);
    ASSERT_EQ(skinUpdates.size(), 1u);
    EXPECT_FLOAT_EQ(transforms[0].world[3].x, 5.f);
    EXPECT_NE(skinUpdates[0].skinning, retained);
    EXPECT_EQ(retained->poseRevision, 1u);
}

TEST_F(SceneBridgeTest, TsaaSettingsRoundTripAndRejectInvalidEdits)
{
    auto             *component = world->CreateActor()->AddComponent<EnvironmentComponent>();
    SceneTsaaSettings settings;
    settings.mode          = SceneTsaaMode::TSAA;
    settings.historyWeight = .8f;
    settings.debug         = SceneTsaaDebug::REJECTION_REASON;
    settings.statistics    = true;
    ASSERT_TRUE(component->SetTsaaSettings(settings));
    EXPECT_FALSE(component->SetHdr(false));
    EXPECT_TRUE(component->GetHdr());
    auto invalid          = settings;
    invalid.historyWeight = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(component->SetTsaaSettings(invalid));
    EXPECT_EQ(component->GetTsaaSettings(), settings);
    std::stringstream stream;
    StreamArchive     storage(stream);
    {
        JsonOutputArchive output(storage);
        component->SaveJson(output);
    }
    EnvironmentComponent restored;
    JsonInputArchive     input(storage);
    restored.LoadJson(input);
    EXPECT_TRUE(input.GetError().empty()) << input.GetError();
    EXPECT_EQ(restored.GetTsaaSettings(), settings);
    bridge.SetWorld(world.Get());
    FramePacket packet;
    packet.sequence = ++sequence;
    EXPECT_FALSE(bridge.Append(packet, SCENE, {0, 1}));
    ASSERT_EQ(packet.extensions.size(), 1u);
    EXPECT_TRUE(packet.extensions.front().conservativeRasterVisibility);
    SceneViewSettings expected;
    expected.hdr  = 1;
    expected.tsaa = settings;
    EXPECT_EQ(packet.extensions.front().bytes, SceneViewInput(Name("aurora.scene"), {0, 1}, expected).bytes);
}

TEST(ScenePhysicalLightingJson, TsaaLegacyDefaultsAndRawEnumBoundariesAreTransactional)
{
    EnvironmentComponent source;
    SceneTsaaSettings    settings;
    settings.mode       = SceneTsaaMode::TSAA;
    settings.debug      = SceneTsaaDebug::REJECTION_REASON;
    settings.statistics = true;
    ASSERT_TRUE(source.SetTsaaSettings(settings));
    std::stringstream encoded;
    OStreamArchive    output(encoded);
    {
        JsonOutputArchive writer(output);
        source.SaveJson(writer);
    }
    for (const auto &[field, end] : {std::pair{"mode", uint64_t(SceneTsaaMode::END)}, std::pair{"debug", uint64_t(SceneTsaaDebug::END)}}) {
        for (uint64_t raw : {end, uint64_t(256), UINT64_MAX}) {
            rapidjson::Document json;
            json.Parse(encoded.str().c_str());
            ASSERT_TRUE(json["elements"].HasMember("tsaa"));
            json["elements"]["tsaa"]["elements"][field].SetUint64(raw);
            rapidjson::StringBuffer                    buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            json.Accept(writer);
            std::stringstream    text(buffer.GetString());
            IStreamArchive       input(text);
            JsonInputArchive     reader(input);
            EnvironmentComponent destination;
            destination.SetExposure(3);
            destination.LoadJson(reader);
            EXPECT_FALSE(reader.GetError().empty());
            EXPECT_EQ(destination.GetTsaaSettings().mode, SceneTsaaMode::NONE);
            EXPECT_FLOAT_EQ(destination.GetExposure(), 3);
        }
    }
    rapidjson::Document json;
    json.Parse(encoded.str().c_str());
    json["elements"].RemoveMember("tsaa");
    rapidjson::StringBuffer                    buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    json.Accept(writer);
    std::stringstream    text(buffer.GetString());
    IStreamArchive       input(text);
    JsonInputArchive     reader(input);
    EnvironmentComponent legacy;
    legacy.LoadJson(reader);
    EXPECT_TRUE(reader.GetError().empty()) << reader.GetError();
    EXPECT_EQ(legacy.GetTsaaSettings(), SceneTsaaSettings{});
}

TEST(EnvironmentBloomJson, RoundTripLegacyDefaultTransactionalRejectionAndWorldCookValidation)
{
    EnvironmentComponent source;
    SceneBloomSettings   bloom;
    bloom.enabled         = true;
    bloom.threshold       = 1.25f;
    bloom.softKnee        = 0.45f;
    bloom.intensity       = 0.32f;
    bloom.scatter         = 0.65f;
    bloom.clamp           = 28.f;
    bloom.anamorphicRatio = 0.52f;
    bloom.anamorphicTint  = {1.f, 0.89f, 0.74f};
    ASSERT_TRUE(source.SetBloomSettings(bloom));
    EXPECT_FALSE(source.SetHdr(false));
    EXPECT_TRUE(source.GetHdr());

    std::stringstream encoded;
    OStreamArchive    output(encoded);
    {
        JsonOutputArchive writer(output);
        source.SaveJson(writer);
    }

    // Round-trip preserves every bloom field.
    {
        std::stringstream    text(encoded.str());
        IStreamArchive       input(text);
        JsonInputArchive     reader(input);
        EnvironmentComponent loaded;
        loaded.LoadJson(reader);
        EXPECT_TRUE(reader.GetError().empty()) << reader.GetError();
        EXPECT_EQ(loaded.GetBloomSettings(), bloom);
    }

    // Out-of-range JSON values rejected by reflected setters fail LoadJson transactionally.
    for (const auto &[field, badVal] :
         {std::pair{"threshold", -1.0}, std::pair{"intensity", 99.0}, std::pair{"scatter", 0.0}, std::pair{"anamorphicRatio", 2.0}}) {
        rapidjson::Document json;
        json.Parse(encoded.str().c_str());
        ASSERT_TRUE(json["elements"].HasMember("bloom"));
        json["elements"]["bloom"]["elements"][field].SetDouble(badVal);
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        json.Accept(writer);
        std::stringstream    text(buffer.GetString());
        IStreamArchive       input(text);
        JsonInputArchive     reader(input);
        EnvironmentComponent destination;
        destination.SetExposure(2.5f);
        destination.LoadJson(reader);
        EXPECT_FALSE(reader.GetError().empty()) << "Expected rejection for bloom." << field;
        EXPECT_FLOAT_EQ(destination.GetExposure(), 2.5f);
        EXPECT_EQ(destination.GetBloomSettings(), SceneBloomSettings{});
    }

    // Legacy JSON missing "bloom" loads cleanly with default SceneBloomSettings.
    {
        rapidjson::Document json;
        json.Parse(encoded.str().c_str());
        json["elements"].RemoveMember("bloom");
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        json.Accept(writer);
        std::stringstream    text(buffer.GetString());
        IStreamArchive       input(text);
        JsonInputArchive     reader(input);
        EnvironmentComponent legacy;
        legacy.LoadJson(reader);
        EXPECT_TRUE(reader.GetError().empty()) << reader.GetError();
        EXPECT_EQ(legacy.GetBloomSettings(), SceneBloomSettings{});
    }

    // CookWorldJson succeeds on valid bloom and omitted legacy bloom, and rejects {hdr=false, bloom.enabled=true}.
    {
        WorldPtr world = World::CreateWorld();
        auto    *env   = world->CreateActor("Env")->AddComponent<EnvironmentComponent>();
        ASSERT_TRUE(env->SetBloomSettings(bloom));
        std::stringstream worldStream;
        OStreamArchive    worldOut(worldStream);
        {
            JsonOutputArchive writer(worldOut);
            SaveWorldJson(*world, writer);
        }
        rapidjson::Document json;
        json.Parse(worldStream.str().c_str());
        ASSERT_FALSE(json.HasParseError());
        rapidjson::Value *envElements = nullptr;
        for (auto &comp : json["actors"][0]["components"].GetArray()) {
            auto &elems = comp["data"]["elements"];
            if (elems.HasMember("hdr") && elems.HasMember("bloom")) {
                envElements = &elems;
                break;
            }
        }
        ASSERT_NE(envElements, nullptr);
        const auto cookDoc = [&]() {
            rapidjson::StringBuffer                    buffer;
            rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
            json.Accept(writer);
            std::stringstream text(buffer.GetString());
            IStreamArchive    input(text);
            WorldAssetData    product;
            std::string       error;
            const bool        ok = CookWorldJson(input, product, error);
            return std::pair{ok, error};
        };
        const auto [validOk, validErr] = cookDoc();
        EXPECT_TRUE(validOk) << validErr;

        // Invalid {hdr=false, bloom.enabled=true} must fail cook-time validation.
        (*envElements)["hdr"].SetBool(false);
        const auto [badOk, badErr] = cookDoc();
        EXPECT_FALSE(badOk);
        EXPECT_FALSE(badErr.empty());

        // Legacy world omitting "bloom" cooks cleanly with default disabled bloom even on LDR.
        envElements->RemoveMember("bloom");
        const auto [legacyOk, legacyErr] = cookDoc();
        EXPECT_TRUE(legacyOk) << legacyErr;
    }
}

TEST_F(SceneBridgeTest, LodGroupComponentResolvesLevelZeroMeshAndEmitsIncrementalTransformUpdates)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-lod-bridge-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    auto               *manager    = AssetManager::Get();
    const auto          bundle     = "lod-bridge-" + Uuid::Create().ToString();
    NativeFileSystemPtr filesystem = new NativeFileSystem(FilePath(root));
    manager->AddAssetProductBundle(new HashedAssetBundle(filesystem, bundle));

    const Uuid lodUuid  = Uuid::Create();
    const Uuid meshUuid = Uuid::CreateWithSeed(904);
    {
        auto asset = std::static_pointer_cast<Asset<aurora::LodGroup>>(
            manager->CreateBuildAsset(lodUuid, Name(AssetTraits<aurora::LodGroup>::ASSET_TYPE.data())));
        ASSERT_NE(asset, nullptr);
        asset->Data().levels.push_back({1.0f, meshUuid});
        ASSERT_TRUE(manager->SaveAsset(asset, bundle));
    }

    auto *actor = world->CreateActor();
    auto *lod   = actor->AddComponent<LodGroupComponent>();
    lod->SetCastShadow(true);
    lod->SetReceiveShadow(true);
    lod->SetLodGroupUuid(lodUuid);
    ASSERT_NE(lod->GetLodGroupAsset(), nullptr);
    lod->GetLodGroupAsset()->BlockUntilLoaded();
    ASSERT_TRUE(lod->IsLodGroupLoaded());

    bridge.SetWorld(world.Get());
    const auto createdPacket = Sync();
    const auto created       = Commands<CreateRenderEntity>(createdPacket);
    ASSERT_EQ(created.size(), 1u);
    ASSERT_TRUE(created.front().mesh.has_value());
    EXPECT_EQ(created.front().mesh->mesh.resource.product, meshUuid);
    EXPECT_TRUE(created.front().mesh->castShadow);
    EXPECT_TRUE(created.front().mesh->receiveShadow);

    actor->GetComponent<TransformComponent>()->SetWorldTranslation({2.0f, 3.0f, 4.0f});
    const auto movedPacket = Sync();
    EXPECT_TRUE(Commands<CreateRenderEntity>(movedPacket).empty());
    EXPECT_TRUE(Commands<SetRenderMesh>(movedPacket).empty());
    EXPECT_TRUE(Commands<SetRenderVisibility>(movedPacket).empty());
    const auto moved = Commands<SetRenderTransform>(movedPacket);
    ASSERT_EQ(moved.size(), 1u);
    EXPECT_FLOAT_EQ(moved.front().world.v[12], 2.0f);
    EXPECT_FLOAT_EQ(moved.front().world.v[13], 3.0f);
    EXPECT_FLOAT_EQ(moved.front().world.v[14], 4.0f);

    std::filesystem::remove_all(root, error);
}

TEST_F(SceneBridgeTest, LodGroupComponentEmitsAllLevelsWithNonOverlappingDistanceBands)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-lod-multi-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    auto               *manager    = AssetManager::Get();
    const auto          bundle     = "lod-multi-" + Uuid::Create().ToString();
    NativeFileSystemPtr filesystem = new NativeFileSystem(FilePath(root));
    manager->AddAssetProductBundle(new HashedAssetBundle(filesystem, bundle));

    const Uuid lodUuid   = Uuid::Create();
    const Uuid mesh0Uuid = Uuid::CreateWithSeed(910);
    const Uuid mesh1Uuid = Uuid::CreateWithSeed(911);
    const Uuid mesh2Uuid = Uuid::CreateWithSeed(912);
    {
        auto asset = std::static_pointer_cast<Asset<aurora::LodGroup>>(
            manager->CreateBuildAsset(lodUuid, Name(AssetTraits<aurora::LodGroup>::ASSET_TYPE.data())));
        ASSERT_NE(asset, nullptr);
        asset->Data().levels.push_back({1.0f, mesh0Uuid});
        asset->Data().levels.push_back({0.25f, mesh1Uuid});
        asset->Data().levels.push_back({0.1f, mesh2Uuid});
        ASSERT_TRUE(manager->SaveAsset(asset, bundle));
    }

    auto *actor = world->CreateActor();
    auto *lod   = actor->AddComponent<LodGroupComponent>();
    lod->SetCastShadow(true);
    lod->SetLodGroupUuid(lodUuid);
    ASSERT_NE(lod->GetLodGroupAsset(), nullptr);
    lod->GetLodGroupAsset()->BlockUntilLoaded();
    ASSERT_TRUE(lod->IsLodGroupLoaded());

    bridge.SetWorld(world.Get());
    const auto packet  = Sync();
    const auto created = Commands<CreateRenderEntity>(packet);
    ASSERT_EQ(created.size(), 3u);
    EXPECT_EQ(created[0].mesh->mesh.resource.product, mesh0Uuid);
    EXPECT_EQ(created[1].mesh->mesh.resource.product, mesh1Uuid);
    EXPECT_EQ(created[2].mesh->mesh.resource.product, mesh2Uuid);

    EXPECT_FLOAT_EQ(created[0].visibility.minDrawDistance, 0.f);
    EXPECT_GT(created[0].visibility.maxDrawDistance, 0.f);
    EXPECT_FLOAT_EQ(created[1].visibility.minDrawDistance, created[0].visibility.maxDrawDistance);
    EXPECT_GT(created[1].visibility.maxDrawDistance, created[1].visibility.minDrawDistance);
    EXPECT_FLOAT_EQ(created[2].visibility.minDrawDistance, created[1].visibility.maxDrawDistance);
    EXPECT_FLOAT_EQ(created[2].visibility.maxDrawDistance, 0.f);

    std::filesystem::remove_all(root, error);
}

TEST_F(SceneBridgeTest, InstancedStaticMeshComponentSubmitsSingleEntityAndUpdatesBatch)
{
    const Uuid meshUuid = Uuid::CreateWithSeed(950);
    auto      *actor    = world->CreateActor();
    auto      *inst     = actor->AddComponent<InstancedStaticMeshComponent>();
    inst->SetMeshUuid(meshUuid);
    inst->SetCastShadow(true);
    inst->SetReceiveShadow(true);
    inst->SetDrawDistanceRange(0.f, 250.f);
    for (int i = 0; i < 50; ++i) {
        Matrix4 m = RenderIdentityMatrix();
        m.v[12]   = static_cast<float>(i) * 4.f;
        inst->AddInstance(m);
    }

    bridge.SetWorld(world.Get());
    const auto first   = Sync();
    const auto created = Commands<CreateRenderEntity>(first);
    ASSERT_EQ(created.size(), 1u);
    ASSERT_TRUE(created.front().mesh.has_value());
    EXPECT_EQ(created.front().mesh->mesh.resource.product, meshUuid);
    EXPECT_TRUE(created.front().mesh->castShadow);
    EXPECT_FLOAT_EQ(created.front().visibility.maxDrawDistance, 250.f);
    ASSERT_NE(created.front().instances, nullptr);
    EXPECT_EQ(created.front().instances->transforms.size(), 50u);

    // Unchanged frame emits zero commands.
    const auto unchanged = Sync();
    EXPECT_TRUE(Commands<CreateRenderEntity>(unchanged).empty());
    EXPECT_TRUE(Commands<SetRenderInstances>(unchanged).empty());

    // Adding an instance updates via SetRenderInstances without recreating the entity.
    Matrix4 extra = RenderIdentityMatrix();
    extra.v[12]   = 200.f;
    inst->AddInstance(extra);
    const auto updated = Sync();
    EXPECT_TRUE(Commands<CreateRenderEntity>(updated).empty());
    const auto setInst = Commands<SetRenderInstances>(updated);
    ASSERT_EQ(setInst.size(), 1u);
    ASSERT_NE(setInst.front().instances, nullptr);
    EXPECT_EQ(setInst.front().instances->transforms.size(), 51u);
    EXPECT_GT(setInst.front().instances->revision, created.front().instances->revision);
}

TEST_F(SceneBridgeTest, IncrementalDirtySyncSkipsUntouchedActorsAndPatchesSnapshot)
{
    constexpr size_t COUNT = 64;
    std::vector<Actor *> actors;
    actors.reserve(COUNT);
    for (size_t i = 0; i < COUNT; ++i) {
        auto *actor = world->CreateActor();
        actor->GetComponent<TransformComponent>()->SetLocalTranslation({static_cast<float>(i), 0.f, 0.f});
        actor->AddComponent<StaticMeshComponent>()->SetMeshUuid(Uuid::CreateWithSeed(1000 + static_cast<uint32_t>(i)));
        actors.push_back(actor);
    }

    bridge.EnableGeometrySnapshots(true);
    bridge.SetWorld(world.Get());

    const auto initialPacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), COUNT);
    EXPECT_EQ(Commands<CreateRenderEntity>(initialPacket).size(), COUNT);
    const auto initialSnapshot = bridge.GeometrySnapshot();
    ASSERT_NE(initialSnapshot, nullptr);
    ASSERT_EQ(initialSnapshot->instances.size(), COUNT);

    // Steady-state frame evaluates zero actors and preserves the immutable snapshot instance.
    const auto steadyPacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 0u);
    EXPECT_TRUE(steadyPacket.commands.empty());
    EXPECT_TRUE(steadyPacket.releasedResources.empty());
    EXPECT_EQ(bridge.GeometrySnapshot(), initialSnapshot);

    // Moving a single actor evaluates only that actor and emits an incremental snapshot delta.
    Actor *movedActor = actors[17];
    movedActor->GetComponent<TransformComponent>()->SetLocalTranslation({100.f, 20.f, -5.f});
    const auto movePacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 1u);
    const auto transformUpdates = Commands<SetRenderTransform>(movePacket);
    ASSERT_EQ(transformUpdates.size(), 1u);
    EXPECT_FLOAT_EQ(transformUpdates.front().world.v[12], 100.f);
    EXPECT_FLOAT_EQ(transformUpdates.front().world.v[13], 20.f);
    EXPECT_FLOAT_EQ(transformUpdates.front().world.v[14], -5.f);
    const auto movedSnapshot = bridge.GeometrySnapshot();
    ASSERT_NE(movedSnapshot, nullptr);
    EXPECT_EQ(movedSnapshot->baseVersion, initialSnapshot->version);
    EXPECT_EQ(movedSnapshot->instances.size(), COUNT);
    ASSERT_EQ(movedSnapshot->changed.size(), 1u);
    EXPECT_TRUE(movedSnapshot->removed.empty());
    EXPECT_EQ(movedSnapshot->instances[movedSnapshot->changed.front()].actor, movedActor->GetUuid());
    EXPECT_FLOAT_EQ(movedSnapshot->instances[movedSnapshot->changed.front()].world.v[12], 100.f);

    // Updating a render component setter marks only that actor dirty.
    Actor *editedActor = actors[5];
    editedActor->GetComponent<StaticMeshComponent>()->SetMaterialUuid(Uuid::CreateWithSeed(5555));
    const auto editPacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 1u);
    const auto editedSnapshot = bridge.GeometrySnapshot();
    ASSERT_NE(editedSnapshot, nullptr);
    EXPECT_EQ(editedSnapshot->baseVersion, movedSnapshot->version);
    ASSERT_EQ(editedSnapshot->changed.size(), 1u);
    EXPECT_EQ(editedSnapshot->instances[editedSnapshot->changed.front()].actor, editedActor->GetUuid());
    EXPECT_EQ(editedSnapshot->instances[editedSnapshot->changed.front()].material, Uuid::CreateWithSeed(5555));

    // Detaching one actor destroys only its entity and releases only its unique mesh resource without scanning peers.
    const Uuid detachedId = actors[3]->GetUuid();
    auto       detached   = world->DetachFromWorld(actors[3]);
    ASSERT_NE(detached, nullptr);
    const auto detachPacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 0u);
    EXPECT_EQ(Commands<DestroyRenderEntity>(detachPacket).size(), 1u);
    EXPECT_EQ(detachPacket.releasedResources.size(), 1u);
    const auto detachedSnapshot = bridge.GeometrySnapshot();
    ASSERT_NE(detachedSnapshot, nullptr);
    EXPECT_EQ(detachedSnapshot->baseVersion, editedSnapshot->version);
    EXPECT_EQ(detachedSnapshot->instances.size(), COUNT - 1u);
    EXPECT_TRUE(detachedSnapshot->changed.empty());
    ASSERT_EQ(detachedSnapshot->removed.size(), 1u);
    EXPECT_EQ(detachedSnapshot->removed.front(), detachedId);

    // Re-attaching an actor evaluates only the newly attached actor.
    Actor *reattached = world->AttachToWorld(std::move(detached));
    ASSERT_NE(reattached, nullptr);
    const auto attachPacket = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 1u);
    EXPECT_EQ(Commands<CreateRenderEntity>(attachPacket).size(), 1u);
    const auto reattachedSnapshot = bridge.GeometrySnapshot();
    ASSERT_NE(reattachedSnapshot, nullptr);
    EXPECT_EQ(reattachedSnapshot->baseVersion, detachedSnapshot->version);
    EXPECT_EQ(reattachedSnapshot->instances.size(), COUNT);
    ASSERT_EQ(reattachedSnapshot->changed.size(), 1u);
    EXPECT_EQ(reattachedSnapshot->instances[reattachedSnapshot->changed.front()].actor, detachedId);
    EXPECT_TRUE(reattachedSnapshot->removed.empty());

    // Final steady-state frame is back to O(1) zero-actor evaluation.
    const auto finalSteady = Sync();
    EXPECT_EQ(bridge.LastAppendEvaluatedActorCount(), 0u);
    EXPECT_TRUE(finalSteady.commands.empty());
    EXPECT_EQ(bridge.GeometrySnapshot(), reattachedSnapshot);
}
