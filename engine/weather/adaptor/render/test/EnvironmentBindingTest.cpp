//
// Created on 2026/11/10.
//
#include <content/assets/WorldSource.h>
#include <weather/adaptor/EnvironmentRenderSource.h>

#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/renderer/SceneExtensionRetirementQueue.h>

#include "SceneExtensionTestSupport.h"
#include <core/archive/StreamArchive.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationUtil.h>
#include <framework/world/WorldDesc.h>
#include <gtest/gtest.h>
#include <limits>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>
#include <sstream>
#include <utility>
#include <weather/IWeatherSession.h>
#include <weather/adaptor/CelestialLightComponent.h>
#include <weather/adaptor/EnvironmentComponent.h>
#include <weather/adaptor/EnvironmentFrameEvaluator.h>
#include <weather/render/EnvironmentRenderFeature.h>
#include <weather/world/WeatherSystem.h>

#if __has_include(<weather/WeatherSession.h>)
    #error Presentation consumers must not inherit the private simulation host header.
#endif

using namespace sky;
using namespace sky::weather;

namespace {
    class SnapshotSession final : public IWeatherSession {
    public:
        WeatherSnapshot                        value;
        mutable uint32_t                       acquisitions = 0;
        bool                                   changing     = false;
        std::shared_ptr<const WeatherSnapshot> AcquireSnapshot() const override
        {
            ++acquisitions;
            auto copy = std::make_shared<WeatherSnapshot>(value);
            if (changing)
                copy->stamp.revision += acquisitions;
            return copy;
        }
        WeatherResult<uint64_t> Enqueue(const WeatherCommand &) override
        {
            return WeatherError{WeatherErrorCode::NOT_READY, "Read-only fixture"};
        }
        std::vector<WeatherCommandCompletion> DrainCompletions() override
        {
            return {};
        }
        WeatherDiagnostics GetDiagnostics() const override
        {
            return {};
        }
        WeatherStatus Save(WeatherCheckpoint &) const override
        {
            return WeatherError{WeatherErrorCode::NOT_READY, "Read-only fixture"};
        }
        WeatherStatus Restore(const WeatherCheckpoint &) override
        {
            return WeatherError{WeatherErrorCode::NOT_READY, "Read-only fixture"};
        }
    };
    class SnapshotProvider final : public IWeatherWorldProvider {
    public:
        std::unordered_map<Uuid, std::shared_ptr<SnapshotSession>> sessions;
        uint32_t                                                   resolutions = 0;
        WeatherResult<std::shared_ptr<IWeatherSession>>            Resolve(const Uuid &world) override
        {
            ++resolutions;
            const auto found = sessions.find(world);
            if (found == sessions.end())
                return WeatherError{WeatherErrorCode::NOT_READY, "No fixture session"};
            return std::shared_ptr<IWeatherSession>(found->second);
        }
    };
    class EnvironmentBinding : public testing::Test {
    protected:
        void SetUp() override
        {
            ASSERT_FALSE(Interface<IWeatherWorldProvider>::Get()->GetApi());
            Interface<IWeatherWorldProvider>::Get()->Register(provider);
            ASSERT_TRUE(EnvironmentRegistry::Get()->Attach(world, component));
            EnvironmentSettings settings;
            settings.values.clouds.scale = 10.f;
            settings.weather             = {true, true, true, true, true};
            ASSERT_TRUE(component.SetSettings(settings));
            session                         = std::make_shared<SnapshotSession>();
            session->value.stamp            = {world, 1, 1, 0, 0};
            session->value.state.extinction = 0.2f;
            session->value.state.wind       = {10, 0, 0};
            provider.sessions[world]        = session;
            context.scene                   = {63, 1};
            context.hostEpoch               = 1;
            context.renderer.deviceEpoch    = 1;
            context.shaders.sources         = std::make_shared<aurora::ShaderFileSystem>();
            views                           = {{world, {0, 1}}, {world, {1, 1}}};
            context.views                   = views;
        }
        void TearDown() override
        {
            EnvironmentRegistry::Get()->Detach(world, component);
            Interface<IWeatherWorldProvider>::Get()->UnRegister();
        }
        EnvironmentFrame Read(const aurora::FramePacket &packet, size_t index = 0)
        {
            auto decoded = DecodeEnvironmentFrame(packet.extensions.at(index));
            EXPECT_TRUE(std::holds_alternative<EnvironmentFrame>(decoded));
            return std::holds_alternative<EnvironmentFrame>(decoded) ? std::get<EnvironmentFrame>(decoded) : EnvironmentFrame{};
        }
        Uuid                                          world = Uuid::Create();
        EnvironmentComponent                          component;
        SnapshotProvider                              provider;
        std::shared_ptr<SnapshotSession>              session;
        std::shared_ptr<EnvironmentFrameEvaluator>    evaluator = std::make_shared<EnvironmentFrameEvaluator>();
        WeatherLightInputs                            lights{evaluator};
        EnvironmentRenderSource                       source{{aurora::BuiltinRenderFeatureIndex::WEATHER, 1}, evaluator};
        aurora::SceneExtensionSourceContext           context;
        std::vector<aurora::SceneExtensionSourceView> views;
    };
} // namespace

TEST_F(EnvironmentBinding, PacketSharesSunMoonAndViewsAndRefreshesNextExtraction)
{
    const auto              sunId = Uuid::Create(), moonId = Uuid::Create(), otherWorld = Uuid::Create();
    CelestialLightComponent sun, moon;
    moon.SetMoon(true);
    ASSERT_TRUE(CelestialLightRegistry::Get()->Attach(world, sunId, sun));
    ASSERT_TRUE(CelestialLightRegistry::Get()->Attach(world, moonId, moon));
    EnvironmentComponent other;
    ASSERT_TRUE(EnvironmentRegistry::Get()->Attach(otherWorld, other));
    struct Cleanup {
        Uuid                     world, sunId, moonId, otherWorld;
        CelestialLightComponent &sun, &moon;
        EnvironmentComponent    &other;
        ~Cleanup()
        {
            CelestialLightRegistry::Get()->Detach(world, sunId, sun);
            CelestialLightRegistry::Get()->Detach(world, moonId, moon);
            EnvironmentRegistry::Get()->Detach(otherWorld, other);
        }
    } cleanup{world, sunId, moonId, otherWorld, sun, moon, other};
    auto settings                   = component.GetSettings();
    settings.celestial.enabled      = true;
    settings.celestial.unit         = CelestialLightUnit::LUX;
    settings.celestial.sunIntensity = 120000.f;
    ASSERT_TRUE(component.SetSettings(settings));
    auto otherSettings                  = other.GetSettings();
    otherSettings.values.fog.extinction = 0.7f;
    ASSERT_TRUE(other.SetSettings(otherSettings));
    views.push_back({otherWorld, {2, 1}});
    context.views     = views;
    session->changing = true;

    aurora::FramePacket packet;
    packet.timeSeconds = 42;
    {
        auto extraction = lights.BeginExtraction(packet.timeSeconds);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        auto sunResult = lights.Evaluate(world, sunId, {});
        ASSERT_TRUE(std::holds_alternative<std::optional<aurora::RenderLightDesc>>(sunResult));
        const auto sunLight             = *std::get<std::optional<aurora::RenderLightDesc>>(sunResult);
        settings.celestial.sunIntensity = 60000.f;
        ASSERT_TRUE(component.SetSettings(settings));
        session->value.state.extinction = 0.8f;
        auto moonResult                 = lights.Evaluate(world, moonId, {});
        ASSERT_TRUE(std::holds_alternative<std::optional<aurora::RenderLightDesc>>(moonResult));
        const auto moonLight = *std::get<std::optional<aurora::RenderLightDesc>>(moonResult);
        ASSERT_FALSE(source.Append(packet, context));
        EXPECT_EQ(provider.resolutions, 1u);
        EXPECT_EQ(session->acquisitions, 1u);
        ASSERT_EQ(packet.extensions.size(), 3u);
        const auto frame = Read(packet);
        EXPECT_EQ(frame.source->revision, Read(packet, 1).source->revision);
        EXPECT_FLOAT_EQ(frame.values.fog.extinction, 0.2f);
        EXPECT_FLOAT_EQ(frame.celestial.sunRadiance.x, sunLight.color.x * sunLight.intensity);
        EXPECT_FLOAT_EQ(frame.celestial.moonRadiance.x, moonLight.color.x * moonLight.intensity);
        EXPECT_FLOAT_EQ(frame.celestial.sunDirection.y, -sunLight.direction.y);
        EXPECT_FLOAT_EQ(frame.celestial.moonDirection.y, -moonLight.direction.y);
        EXPECT_FLOAT_EQ(Read(packet, 2).values.fog.extinction, 0.7f);
        EXPECT_DOUBLE_EQ(Read(packet, 2).animationSeconds, 42);
    }
    aurora::FramePacket next;
    next.timeSeconds = 43;
    {
        auto extraction = lights.BeginExtraction(next.timeSeconds);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        ASSERT_FALSE(source.Append(next, context));
        EXPECT_EQ(session->acquisitions, 2u);
        EXPECT_FLOAT_EQ(Read(next).values.fog.extinction, 0.8f);
        EXPECT_FLOAT_EQ(Read(next).celestial.sunRadiance.x, Read(packet).celestial.sunRadiance.x * 0.5f);
    }
    EXPECT_FLOAT_EQ(Read(packet).values.fog.extinction, 0.2f);
}

TEST_F(EnvironmentBinding, ExtractionFreezesFailureAndSurvivesProviderDestruction)
{
    provider.sessions.clear();
    auto providerOwner = std::make_unique<WeatherLightInputs>(evaluator);
    {
        auto extraction = providerOwner->BeginExtraction(1);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        EXPECT_TRUE(std::holds_alternative<aurora::RendererError>(lights.BeginExtraction(2)));
        const auto failed = evaluator->Evaluate(world, 1);
        ASSERT_TRUE(failed.error);
        provider.sessions[world] = session;
        aurora::FramePacket samePacket;
        EXPECT_TRUE(source.Append(samePacket, context));
        EXPECT_TRUE(samePacket.extensions.empty());
        EXPECT_EQ(provider.resolutions, 1u);
        EXPECT_EQ(session->acquisitions, 0u);
        providerOwner.reset();
    }
    EXPECT_TRUE(std::holds_alternative<aurora::RendererError>(lights.BeginExtraction(std::numeric_limits<double>::infinity())));
    aurora::FramePacket recovered;
    ASSERT_FALSE(source.Append(recovered, context));
    EXPECT_EQ(provider.resolutions, 2u);
    EXPECT_EQ(session->acquisitions, 1u);
    EXPECT_TRUE(source.GetIssues().empty());
}

TEST_F(EnvironmentBinding, MultipleViewsAcquireOnceAndKeepTheirCommittedVersion)
{
    session->changing = true;
    aurora::FramePacket packet;
    ASSERT_FALSE(source.Append(packet, context));
    ASSERT_EQ(packet.extensions.size(), 2u);
    EXPECT_EQ(provider.resolutions, 1u);
    EXPECT_EQ(session->acquisitions, 1u);
    const auto first = Read(packet), second = Read(packet, 1);
    ASSERT_TRUE(first.source);
    ASSERT_TRUE(second.source);
    EXPECT_EQ(first.source->revision, second.source->revision);
    session->value.state.extinction = 0.8f;
    auto settings                   = component.GetSettings();
    settings.values.fog.color       = {1, 0, 0};
    ASSERT_TRUE(component.SetSettings(settings));
    aurora::FramePacket next;
    ASSERT_FALSE(source.Append(next, context));
    EXPECT_FLOAT_EQ(Read(next).values.fog.extinction, 0.8f);
    EXPECT_FLOAT_EQ(Read(packet).values.fog.extinction, 0.2f);
    EXPECT_NE(Read(next).values.fog.color.x, Read(packet).values.fog.color.x);
    settings.weather = {};
    ASSERT_TRUE(component.SetSettings(settings));
    const auto          calls = provider.resolutions;
    aurora::FramePacket authored;
    ASSERT_FALSE(source.Append(authored, context));
    EXPECT_EQ(provider.resolutions, calls);
    EXPECT_FALSE(Read(authored).source);
}

TEST_F(EnvironmentBinding, MissingOptionalSourceFallsBackAndInvalidWorldNeverDoes)
{
    provider.sessions.clear();
    aurora::FramePacket required;
    EXPECT_TRUE(source.Append(required, context));
    EXPECT_TRUE(required.extensions.empty());
    EXPECT_TRUE(required.featureCommands.empty());
    ASSERT_EQ(source.GetIssues().size(), 1u);
    EXPECT_FALSE(source.GetIssues()[0].authoredFallback);
    auto settings                   = component.GetSettings();
    settings.weather.requireWeather = false;
    ASSERT_TRUE(component.SetSettings(settings));
    aurora::FramePacket optional;
    optional.timeSeconds = 42;
    ASSERT_FALSE(source.Append(optional, context));
    EXPECT_FALSE(Read(optional).source);
    EXPECT_DOUBLE_EQ(Read(optional).animationSeconds, 42.0);
    EXPECT_FLOAT_EQ(Read(optional).values.fog.extinction, settings.values.fog.extinction);
    ASSERT_EQ(source.GetIssues().size(), 1u);
    EXPECT_TRUE(source.GetIssues()[0].authoredFallback);
    provider.sessions[world]   = session;
    session->value.stamp.world = Uuid::Create();
    aurora::FramePacket wrong;
    EXPECT_TRUE(source.Append(wrong, context));
    EXPECT_TRUE(wrong.extensions.empty());
    session->value.stamp.world = world;
    aurora::FramePacket recovered;
    ASSERT_FALSE(source.Append(recovered, context));
    EXPECT_TRUE(source.GetIssues().empty());
    EXPECT_TRUE(Read(recovered).source);
    session->value.stopped = true;
    aurora::FramePacket stopped;
    ASSERT_FALSE(source.Append(stopped, context));
    EXPECT_FALSE(Read(stopped).source);
    ASSERT_EQ(source.GetIssues().size(), 1u);
    EXPECT_TRUE(source.GetIssues()[0].authoredFallback);
}

TEST_F(EnvironmentBinding, FailedAppendDoesNotAdvanceMotionAndRebindKeepsSession)
{
    aurora::FramePacket first;
    {
        auto extraction = lights.BeginExtraction(first.timeSeconds);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        ASSERT_FALSE(source.Append(first, context));
    }
    session->value.simulationSeconds = 1;
    session->value.state.wind.x      = 100;
    ++session->value.stamp.revision;
    views[1].output = views[0].output;
    aurora::FramePacket failed;
    {
        auto extraction = lights.BeginExtraction(failed.timeSeconds);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        EXPECT_TRUE(source.Append(failed, context));
    }
    EXPECT_TRUE(failed.extensions.empty());
    views[1].output                  = {1, 1};
    session->value.simulationSeconds = 2;
    session->value.state.wind.x      = 30;
    ++session->value.stamp.revision;
    ++context.hostEpoch;
    ++context.renderer.deviceEpoch;
    aurora::FramePacket next;
    {
        auto extraction = lights.BeginExtraction(next.timeSeconds);
        ASSERT_TRUE(std::holds_alternative<std::unique_ptr<aurora::ISceneLightInputExtraction>>(extraction));
        ASSERT_FALSE(source.Append(next, context));
    }
    EXPECT_FLOAT_EQ(Read(next).cloudOffset.x, 4.f);
    EXPECT_EQ(next.featureCommands.size(), 1u);
    EXPECT_FLOAT_EQ(Read(next, 1).cloudOffset.x, 4.f);
    EnvironmentRegistry::Get()->Detach(world, component);
    ASSERT_TRUE(EnvironmentRegistry::Get()->Attach(world, component));
    aurora::FramePacket reattached;
    ASSERT_FALSE(source.Append(reattached, context));
    EXPECT_FLOAT_EQ(Read(reattached).cloudOffset.x, 6.f);
}

TEST(EnvironmentBindingWorld, RealWorldTransitionsPauseSeekAndRenderingRetirementAreIndependent)
{
    aurora::test::SceneExtensionRetirementScope scope;
    std::string error;
    ASSERT_TRUE(RegisterWeatherWorld(error)) << error;
    struct Cleanup {
        ~Cleanup()
        {
            UnregisterWeatherWorld();
        }
    } cleanup;
    WorldPtr      world(World::CreateWorld());
    WeatherConfig config;
    config.stepSeconds = 0.125;
    WorldDesc desc;
    desc.subSystems.push_back({Name("Weather"), Any(config), true});
    ASSERT_TRUE(world->Build(desc));
    auto  actor     = std::make_unique<Actor>(Uuid::Create());
    auto *component = actor->AddComponent<EnvironmentComponent>();
    ASSERT_TRUE(component);
    EnvironmentSettings settings;
    settings.weather             = {true, true, true, true, true};
    settings.values.clouds.scale = 10;
    ASSERT_TRUE(component->SetSettings(settings));
    ASSERT_TRUE(world->TryAttachToWorld(actor));
    auto resolved = Interface<IWeatherWorldProvider>::Get()->GetApi()->Resolve(world->GetRuntimeId());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IWeatherSession>>(resolved));
    auto           session = std::get<std::shared_ptr<IWeatherSession>>(resolved);
    WeatherCommand rain;
    rain.value                = 1;
    rain.target.extinction    = 1;
    rain.target.cloudCoverage = 1;
    rain.target.wind          = {10, 0, 0};
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue(rain)));
    world->StartSimulation();
    world->Tick(0.25f);
    EnvironmentRenderSource             source({aurora::BuiltinRenderFeatureIndex::WEATHER, 1});
    aurora::SceneExtensionSourceView    view{world->GetRuntimeId(), {0, 1}};
    aurora::SceneExtensionSourceContext context;
    context.scene                = {63, 1};
    context.hostEpoch            = 1;
    context.renderer.deviceEpoch = 1;
    context.shaders.sources      = std::make_shared<aurora::ShaderFileSystem>();
    context.views                = std::span{&view, 1};
    aurora::FramePacket packet;
    ASSERT_FALSE(source.Append(packet, context));
    const auto frame    = std::get<EnvironmentFrame>(DecodeEnvironmentFrame(packet.extensions.front()));
    const auto snapshot = session->AcquireSnapshot();
    ASSERT_TRUE(frame.source);
    EXPECT_EQ(frame.source->revision, snapshot->stamp.revision);
    EXPECT_FLOAT_EQ(frame.values.fog.extinction, snapshot->state.extinction);
    EXPECT_GT(frame.values.fog.extinction, 0);
    EXPECT_LT(frame.values.fog.extinction, 1);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::PAUSE})));
    world->Tick(1.f);
    aurora::FramePacket paused;
    paused.timeSeconds = 5000;
    ASSERT_FALSE(source.Append(paused, context));
    const auto stopped = std::get<EnvironmentFrame>(DecodeEnvironmentFrame(paused.extensions.front()));
    EXPECT_DOUBLE_EQ(stopped.animationSeconds, frame.animationSeconds);
    EXPECT_FLOAT_EQ(stopped.cloudOffset.x, frame.cloudOffset.x);
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::SEEK, {}, 20.0})));
    world->Tick(0);
    aurora::FramePacket sought;
    ASSERT_FALSE(source.Append(sought, context));
    const auto afterSeek = std::get<EnvironmentFrame>(DecodeEnvironmentFrame(sought.extensions.front()));
    EXPECT_GT(afterSeek.source->clockRevision, frame.source->clockRevision);
    EXPECT_DOUBLE_EQ(afterSeek.animationSeconds, 20.0);
    source.RequestRetire();
    std::vector<aurora::SceneExtensionRetirement> retirements;
    aurora::SceneExtensionRetirementQueue::Get()->Drain(retirements);
    EXPECT_FALSE(retirements.empty());
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::RESUME})));
    world->Tick(0.125f);
    EXPECT_GT(session->AcquireSnapshot()->stamp.tick, afterSeek.source->tick);
    EXPECT_FALSE(session->AcquireSnapshot()->stopped);
    const auto oldId = view.world;
    world->Reset();
    EXPECT_TRUE(session->AcquireSnapshot()->stopped);
    aurora::FramePacket removed;
    ASSERT_FALSE(source.Append(removed, context));
    EXPECT_TRUE(removed.extensions.empty());
    EXPECT_FALSE(EnvironmentRegistry::Get()->Find(oldId));
}

namespace {
    bool ApplyCelestialField(CelestialLightComponent &component, std::string_view name, bool value)
    {
        auto candidate = component.GetData();
        if (!SetValue(candidate, name, value))
            return false;
        std::string error;
        return component.ApplyPersistentData(&candidate, error, name);
    }
} // namespace

TEST(CelestialLightEditing, ReflectedConflictingRolePreservesBothBindings)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto sunActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(sunActor->AddComponent<aurora::DirectLightComponent>());
    auto *sun = sunActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(sun);
    const auto sunId = sunActor->GetUuid();
    ASSERT_TRUE(world->TryAttachToWorld(sunActor));
    auto moonActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(moonActor->AddComponent<aurora::DirectLightComponent>());
    auto *moon = moonActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(moon);
    ASSERT_TRUE(moon->SetMoon(true));
    const auto moonId = moonActor->GetUuid();
    ASSERT_TRUE(world->TryAttachToWorld(moonActor));

    EXPECT_TRUE(ApplyCelestialField(*sun, "moon", false));
    EXPECT_FALSE(ApplyCelestialField(*sun, "moon", true));
    EXPECT_FALSE(ApplyCelestialField(*moon, "moon", false));
    EXPECT_FALSE(sun->IsMoon());
    EXPECT_TRUE(moon->IsMoon());
    const auto sunBinding  = CelestialLightRegistry::Get()->Find(world->GetRuntimeId(), sunId);
    const auto moonBinding = CelestialLightRegistry::Get()->Find(world->GetRuntimeId(), moonId);
    ASSERT_TRUE(std::holds_alternative<const CelestialLightSettings *>(sunBinding));
    ASSERT_TRUE(std::holds_alternative<const CelestialLightSettings *>(moonBinding));
    EXPECT_EQ(std::get<const CelestialLightSettings *>(sunBinding), &sun->GetData());
    EXPECT_EQ(std::get<const CelestialLightSettings *>(moonBinding), &moon->GetData());
}

TEST(CelestialLightEditing, JsonRejectsMalformedAndConflictingRolesWithoutMutation)
{
    WorldPtr world(World::CreateWorld());
    ASSERT_TRUE(world->Build({}));
    auto sunActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(sunActor->AddComponent<aurora::DirectLightComponent>());
    ASSERT_TRUE(sunActor->AddComponent<CelestialLightComponent>());
    ASSERT_TRUE(world->TryAttachToWorld(sunActor));
    auto moonActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(moonActor->AddComponent<aurora::DirectLightComponent>());
    auto *moon = moonActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(moon);
    ASSERT_TRUE(moon->SetMoon(true));
    ASSERT_TRUE(world->TryAttachToWorld(moonActor));

    std::stringstream saved;
    OStreamArchive    output(saved);
    {
        JsonOutputArchive archive(output);
        moon->SaveJson(archive);
    }
    const auto baseline = saved.str();
    for (const auto &[value, expected] : {std::pair{"false", "World permits one explicitly bound sun and one moon"},
                                          {"1", "Expected a boolean JSON value"},
                                          {"[]", "Expected a scalar JSON value"},
                                          {"[true]", "Expected a scalar JSON value"}}) {
        rapidjson::Document json, replacement;
        json.Parse(baseline.c_str());
        replacement.Parse(value);
        ASSERT_FALSE(json.HasParseError());
        ASSERT_FALSE(replacement.HasParseError());
        json["elements"]["moon"].CopyFrom(replacement, json.GetAllocator());
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        ASSERT_TRUE(json.Accept(writer));
        std::stringstream stream(buffer.GetString());
        IStreamArchive    input(stream);
        JsonInputArchive  archive(input);
        moon->LoadJson(archive);
        EXPECT_EQ(archive.GetError(), expected) << value;
        EXPECT_TRUE(moon->IsMoon()) << value;
    }
    std::stringstream stream(baseline);
    IStreamArchive    input(stream);
    JsonInputArchive  archive(input);
    moon->LoadJson(archive);
    EXPECT_TRUE(archive.GetError().empty()) << archive.GetError();
    EXPECT_TRUE(moon->IsMoon());
}

TEST(CelestialLightEditing, RolesAreWorldScopedAndCanChangeAfterDetach)
{
    WorldPtr first(World::CreateWorld()), second(World::CreateWorld());
    ASSERT_TRUE(first->Build({}));
    ASSERT_TRUE(second->Build({}));
    auto firstActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(firstActor->AddComponent<aurora::DirectLightComponent>());
    auto *firstRole = firstActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(firstRole);
    auto      *firstActorPtr = firstActor.get();
    const auto firstActorId  = firstActor->GetUuid();
    ASSERT_TRUE(first->TryAttachToWorld(firstActor));
    auto secondActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(secondActor->AddComponent<aurora::DirectLightComponent>());
    auto *secondRole = secondActor->AddComponent<CelestialLightComponent>();
    ASSERT_TRUE(secondRole);
    ASSERT_TRUE(secondRole->SetMoon(true));
    ASSERT_TRUE(second->TryAttachToWorld(secondActor));

    EXPECT_TRUE(ApplyCelestialField(*firstRole, "moon", true));
    EXPECT_TRUE(ApplyCelestialField(*secondRole, "moon", false));
    EXPECT_TRUE(firstRole->IsMoon());
    EXPECT_FALSE(secondRole->IsMoon());
    auto detached = firstActorPtr->DetachComponent(firstRole->GetTypeId());
    ASSERT_TRUE(detached);
    const auto oldBinding = CelestialLightRegistry::Get()->Find(first->GetRuntimeId(), firstActorId);
    ASSERT_TRUE(std::holds_alternative<const CelestialLightSettings *>(oldBinding));
    EXPECT_EQ(std::get<const CelestialLightSettings *>(oldBinding), nullptr);
    auto replacementActor = std::make_unique<Actor>(Uuid::Create());
    ASSERT_TRUE(replacementActor->AddComponent<aurora::DirectLightComponent>());
    ASSERT_TRUE(replacementActor->AddComponent<CelestialLightComponent>());
    ASSERT_TRUE(first->TryAttachToWorld(replacementActor));
    EXPECT_TRUE(ApplyCelestialField(*firstRole, "moon", false));
    EXPECT_FALSE(firstRole->IsMoon());
    EXPECT_FALSE(firstActorPtr->AttachComponent(detached));
    EXPECT_TRUE(detached);
    EXPECT_TRUE(ApplyCelestialField(*firstRole, "moon", true));
    EXPECT_TRUE(firstActorPtr->AttachComponent(detached));
    EXPECT_FALSE(detached);
}

TEST(CelestialLightEditing, DirectionalLightRemovalIsRejectedUntilCelestialBindingIsRemoved)
{
    for (const bool moon : {false, true}) {
        WorldPtr world(World::CreateWorld());
        ASSERT_TRUE(world->Build({}));
        auto *actor = world->CreateActor("Celestial", false);
        auto *light = actor->AddComponent<aurora::DirectLightComponent>();
        auto *role  = actor->AddComponent<CelestialLightComponent>();
        ASSERT_TRUE(light);
        ASSERT_TRUE(role);
        ASSERT_TRUE(role->SetMoon(moon));
        const auto actorId = actor->GetUuid();
        const auto worldId = world->GetRuntimeId();

        EXPECT_FALSE(actor->DetachComponent(light->GetTypeId()));
        EXPECT_FALSE(actor->RemoveComponent<aurora::DirectLightComponent>());
        EXPECT_FALSE(actor->GetLastError().empty());
        EXPECT_EQ(actor->GetComponent<aurora::DirectLightComponent>(), light);
        EXPECT_EQ(std::get<const CelestialLightSettings *>(CelestialLightRegistry::Get()->Find(worldId, actorId)), &role->GetData());

        std::stringstream bytes;
        OStreamArchive    output(bytes);
        {
            JsonOutputArchive archive(output);
            SaveWorldJson(*world, archive);
        }
        WorldPtr         restored(World::CreateWorld());
        IStreamArchive   input(bytes);
        JsonInputArchive archive(input);
        std::string      error;
        ASSERT_TRUE(LoadWorldJson(archive, restored, error)) << error;
        ASSERT_TRUE(restored->Build(*restored->GetMutableWorldDesc()));
        auto *restoredActor = restored->GetActorByUuid(actorId);
        ASSERT_TRUE(restoredActor);
        EXPECT_EQ(restoredActor->GetComponent<CelestialLightComponent>()->IsMoon(), moon);
        const auto restoredId = restored->GetRuntimeId();
        auto       wholeActor = restored->DetachFromWorld(restoredActor);
        ASSERT_TRUE(wholeActor);
        EXPECT_EQ(std::get<const CelestialLightSettings *>(CelestialLightRegistry::Get()->Find(restoredId, actorId)), nullptr);

        ASSERT_TRUE(actor->RemoveComponent<CelestialLightComponent>());
        EXPECT_EQ(std::get<const CelestialLightSettings *>(CelestialLightRegistry::Get()->Find(worldId, actorId)), nullptr);
        EXPECT_TRUE(actor->RemoveComponent<aurora::DirectLightComponent>());
    }
}


TEST_F(EnvironmentBinding, SpatialVolumesEvaluatePerViewportCameraPosition)
{
    session->value.state.cloudCoverage = 0.1f;
    session->value.state.extinction    = 0.001f;
    session->value.state.wind          = {1.f, 0.f, 0.f};

    WeatherVolume storm;
    storm.id                  = Uuid::Create();
    storm.shape               = WeatherVolumeShape::SPHERE;
    storm.worldToLocal        = Matrix4::Identity();
    storm.worldToLocal[3]     = {-100.f, 0.f, 0.f, 1.f};
    storm.radius              = 15.f;
    storm.blendDistance       = 5.f;
    storm.priority            = 10;
    storm.weight              = 1.f;
    storm.state.cloudCoverage = 0.95f;
    storm.state.extinction    = 0.02f;
    storm.state.wind          = {12.f, 0.f, 0.f};
    session->value.volumes    = {storm};

    EnvironmentSettings settings;
    settings.weather.cloudCoverage = true;
    settings.weather.fogExtinction = true;
    settings.weather.cloudWind     = true;
    ASSERT_TRUE(component.SetSettings(settings));

    views[0].cameraPosition = {0.f, 0.f, 0.f};
    views[1].cameraPosition = {100.f, 0.f, 0.f};
    context.views           = views;
    aurora::FramePacket packet;
    packet.timeSeconds = 2.0;
    ASSERT_FALSE(source.Append(packet, context));
    EXPECT_EQ(session->acquisitions, 1u);
    ASSERT_EQ(packet.extensions.size(), 2u);
    const auto outside = Read(packet, 0);
    const auto inside  = Read(packet, 1);
    EXPECT_NEAR(outside.values.clouds.coverage, 0.1f, 1e-4f);
    EXPECT_NEAR(outside.values.fog.extinction, 0.001f, 1e-5f);
    EXPECT_NEAR(inside.values.clouds.coverage, 0.95f, 1e-4f);
    EXPECT_NEAR(inside.values.fog.extinction, 0.02f, 1e-5f);
    EXPECT_NEAR(inside.values.clouds.wind.x, 12.f, 1e-4f);
}
