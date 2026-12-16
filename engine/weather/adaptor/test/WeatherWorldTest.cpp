//
// Created on 2026/11/10.
//

#include <content/assets/ContentReflection.h>
#include <content/assets/WorldSource.h>
#include <core/archive/StreamArchive.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <sstream>
#include <weather/IWeatherSession.h>
#include <weather/assets/WeatherArchive.h>
#include <weather/world/WeatherSystem.h>
#include <weather/world/WeatherVolumeComponent.h>

using namespace sky;
using namespace sky::weather;

#if __has_include(<weather/WeatherSession.h>)
    #error World consumers must not inherit the private simulation host include root.
#endif

namespace {
    std::string WeatherConfigJson(const char *field, const char *value)
    {
        return std::string(R"({"actors":[],"subSystems":[{"name":"Weather","enabled":true,"config":{"classId":")") +
               std::string(TypeInfo<WeatherConfig>::RegisteredId().ToString()) + R"(","elements":{")" + field + "\":" + value + "}}}]}";
    }

    class WeatherReader final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(WeatherReader)
        std::shared_ptr<IWeatherSession> session;
        std::vector<int>                *order    = nullptr;
        uint64_t                         revision = 0;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::All;
        }
        void Tick(float) override
        {
            revision = session->AcquireSnapshot()->stamp.revision;
            order->push_back(1);
        }
        void PostTick(float) override
        {
            order->push_back(3);
        }
    };
    struct Observer final : IWorldSubSystem {
        std::vector<int> *order;
        void              Tick(float) override
        {
            order->push_back(2);
        }
    };
    class WeatherWorld : public testing::Test {
    protected:
        void SetUp() override
        {
            std::string error;
            ASSERT_TRUE(RegisterWeatherWorld(error)) << error;
        }
        void TearDown() override
        {
            UnregisterWeatherWorld();
        }
        WorldPtr Create()
        {
            WorldPtr  world(World::CreateWorld());
            WorldDesc desc;
            desc.subSystems.push_back({Name("Weather"), {}, true});
            EXPECT_TRUE(world->Build(desc)) << world->GetLastError();
            return world;
        }
        std::shared_ptr<IWeatherSession> Resolve(const World &world)
        {
            const auto  result  = Interface<IWeatherWorldProvider>::Get()->GetApi()->Resolve(world.GetRuntimeId());
            const auto *session = std::get_if<std::shared_ptr<IWeatherSession>>(&result);
            EXPECT_NE(session, nullptr);
            return session ? *session : nullptr;
        }
    };
} // namespace

TEST_F(WeatherWorld, PublishesBeforeActorsAndOrdinarySubsystems)
{
    auto world   = Create();
    auto session = Resolve(*world);
    ASSERT_TRUE(session);
    auto *actor = world->CreateActor(false);
    ASSERT_NE(actor, nullptr);
    auto *reader = actor->AddComponent<WeatherReader>();
    ASSERT_NE(reader, nullptr);
    std::vector<int> order;
    reader->session = session;
    reader->order   = &order;
    auto *observer  = new Observer();
    observer->order = &order;
    world->AddSubSystem(Name("Observer"), observer);
    const auto revision = session->AcquireSnapshot()->stamp.revision;
    world->StartSimulation();
    world->Tick(0.125f);
    EXPECT_EQ(reader->revision, revision + 1);
    EXPECT_EQ(order, (std::vector<int>{1, 2, 3}));
    EXPECT_EQ(session->AcquireSnapshot()->stamp.tick, 1u);
}

TEST_F(WeatherWorld, StoppedSimulationPublishesControlsWithoutConsumingTimeDebt)
{
    auto world   = Create();
    auto session = Resolve(*world);
    ASSERT_TRUE(session);
    world->StartSimulation();
    world->Tick(1.f);
    const auto before = session->AcquireSnapshot();
    const auto debt   = session->GetDiagnostics().timeDebt;
    ASSERT_GT(debt, 0.0);
    world->StopSimulation();
    WeatherCommand rain;
    rain.target.rainRate = 1.f;
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue(rain)));
    world->Tick(1.f);
    const auto after = session->AcquireSnapshot();
    EXPECT_EQ(after->stamp.tick, before->stamp.tick);
    EXPECT_DOUBLE_EQ(after->simulationSeconds, before->simulationSeconds);
    EXPECT_DOUBLE_EQ(session->GetDiagnostics().timeDebt, debt);
    EXPECT_FLOAT_EQ(after->state.rainRate, 1.f);
    world->StartSimulation();
    world->Tick(0.f);
    EXPECT_GT(session->AcquireSnapshot()->stamp.tick, after->stamp.tick);
}

TEST_F(WeatherWorld, ResetImmediatelyRevokesOldHandleAndRebindsBeforeTick)
{
    auto world   = Create();
    auto session = Resolve(*world);
    ASSERT_TRUE(session);
    const auto oldId = world->GetRuntimeId();
    ASSERT_TRUE(std::holds_alternative<uint64_t>(session->Enqueue({WeatherCommandType::PAUSE})));
    world->Reset();
    EXPECT_TRUE(std::holds_alternative<WeatherError>(session->Enqueue({WeatherCommandType::RESUME})));
    const auto results = session->DrainCompletions();
    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results.front().outcome, WeatherCommandOutcome::CANCELLED);
    EXPECT_TRUE(std::holds_alternative<WeatherError>(Interface<IWeatherWorldProvider>::Get()->GetApi()->Resolve(oldId)));
    world->Tick(0.f);
    const auto replacement = Resolve(*world);
    ASSERT_TRUE(replacement);
    EXPECT_NE(replacement, session);
    EXPECT_EQ(replacement->AcquireSnapshot()->stamp.generation, 2u);
}

TEST_F(WeatherWorld, MultipleWorldsAndDetachDoNotShareState)
{
    auto a      = Create();
    auto b      = Create();
    auto first  = Resolve(*a);
    auto second = Resolve(*b);
    ASSERT_TRUE(first && second);
    WeatherCommand rain;
    rain.target.rainRate = 1.f;
    ASSERT_TRUE(std::holds_alternative<uint64_t>(first->Enqueue(rain)));
    a->Tick(0.f);
    EXPECT_FLOAT_EQ(first->AcquireSnapshot()->state.rainRate, 1.f);
    EXPECT_FLOAT_EQ(second->AcquireSnapshot()->state.rainRate, 0.f);
    a.Reset(nullptr);
    EXPECT_TRUE(first->AcquireSnapshot()->stopped);
    EXPECT_FALSE(second->AcquireSnapshot()->stopped);
}

TEST_F(WeatherWorld, ShutdownStopsRetainedSessionsAndRejectsDuplicateRegistration)
{
    auto world   = Create();
    auto session = Resolve(*world);
    ASSERT_TRUE(session);
    std::string error;
    EXPECT_FALSE(RegisterWeatherWorld(error));
    EXPECT_TRUE(Interface<IWeatherWorldProvider>::Get()->GetApi());
    UnregisterWeatherWorld();
    EXPECT_FALSE(Interface<IWeatherWorldProvider>::Get()->GetApi());
    EXPECT_TRUE(session->AcquireSnapshot()->stopped);
    world->Tick(1.f);
    EXPECT_TRUE(session->AcquireSnapshot()->stopped);
}

TEST_F(WeatherWorld, InvalidConfigDoesNotAttachSubsystem)
{
    WorldPtr      world(World::CreateWorld());
    WeatherConfig config;
    config.stepSeconds = 0.0;
    WorldDesc desc;
    desc.subSystems.push_back({Name("Weather"), Any(config), true});
    EXPECT_FALSE(world->Build(desc));
    EXPECT_FALSE(world->GetSubSystem(Name("Weather")));
    desc.subSystems.front().config = Any(uint32_t(1));
    EXPECT_FALSE(world->Build(desc));
}

TEST_F(WeatherWorld, DirectJsonRejectsMistypedDoubleConfigBeforePublishingWorld)
{
    for (const char *field : {"stepSeconds", "daySeconds", "timeScale"}) {
        for (const char *value : {"null", "\"0.1\"", "false", "true", "{}", "[]", "[1]", "[1,2]"}) {
            SCOPED_TRACE(field);
            SCOPED_TRACE(value);
            std::stringstream text(WeatherConfigJson(field, value));
            IStreamArchive    input(text);
            JsonInputArchive  archive(input);
            WorldPtr          world(World::CreateWorld());
            std::string       error;
            EXPECT_FALSE(LoadWorldJson(archive, world, error));
            EXPECT_FALSE(archive.GetError().empty());
            EXPECT_EQ(error, archive.GetError());
            EXPECT_EQ(world->GetWorldDesc(), nullptr);
            EXPECT_EQ(world->GetSubSystem(Name("Weather")), nullptr);
        }
    }
}

TEST_F(WeatherWorld, DirectJsonPreservesSupportedDoubleConfigBoundaries)
{
    struct Case {
        const char *field;
        const char *json;
        double WeatherConfig::*member;
        double                 expected;
    };
    for (const auto &value :
         {Case{"stepSeconds", "0.001", &WeatherConfig::stepSeconds, 0.001}, Case{"stepSeconds", "60", &WeatherConfig::stepSeconds, 60.0},
          Case{"daySeconds", "1", &WeatherConfig::daySeconds, 1.0}, Case{"daySeconds", "1e9", &WeatherConfig::daySeconds, 1.e9},
          Case{"timeScale", "0", &WeatherConfig::timeScale, 0.0}, Case{"timeScale", "10000", &WeatherConfig::timeScale, 10000.0}}) {
        SCOPED_TRACE(value.field);
        SCOPED_TRACE(value.json);
        std::stringstream text(WeatherConfigJson(value.field, value.json));
        IStreamArchive    input(text);
        JsonInputArchive  archive(input);
        WorldPtr          world(World::CreateWorld());
        std::string       error;
        ASSERT_TRUE(LoadWorldJson(archive, world, error)) << error;
        ASSERT_TRUE(archive.GetError().empty());
        const auto *desc = world->GetWorldDesc();
        ASSERT_NE(desc, nullptr);
        ASSERT_EQ(desc->subSystems.size(), 1u);
        const auto *config = desc->subSystems.front().config.GetAsConst<WeatherConfig>();
        ASSERT_NE(config, nullptr);
        EXPECT_DOUBLE_EQ(config->*value.member, value.expected);
        EXPECT_FALSE(ValidateWeatherConfig(*config));
    }
}

TEST_F(WeatherWorld, WeatherVolumeComponentSyncsInlineVolumesAndTransformOnPreTick)
{
    WorldPtr world(World::CreateWorld());
    auto     weather = std::make_unique<WeatherSystem>();
    WeatherConfig config;
    config.initial.rainRate      = 0.f;
    config.initial.cloudCoverage = 0.1f;
    ASSERT_FALSE(weather->SetConfig(config));
    world->AddSubSystem(Name(WeatherSystem::NAME.data()), weather.release());

    auto *actor = world->CreateActor("StormBox");
    ASSERT_NE(actor, nullptr);
    auto *transform = actor->GetComponent<TransformComponent>();
    if (!transform)
        transform = actor->AddComponent<TransformComponent>();
    ASSERT_NE(transform, nullptr);
    Transform local;
    local.translation = {30.f, 0.f, 0.f};
    transform->SetLocalTransform(local);
    auto *volume = actor->AddComponent<WeatherVolumeComponent>();
    ASSERT_NE(volume, nullptr);
    WeatherVolumeSettings settings;
    settings.shape               = WeatherVolumeShape::BOX;
    settings.halfExtents         = {5.f, 5.f, 5.f};
    settings.blendDistance       = 5.f;
    settings.priority            = 10;
    settings.weight              = 1.f;
    settings.state.rainRate      = 0.5f;
    settings.state.cloudCoverage = 0.9f;
    ASSERT_TRUE(volume->SetSettings(settings));

    world->StartSimulation();
    world->Tick(0.1f);

    auto *provider = Interface<IWeatherWorldProvider>::Get()->GetApi();
    ASSERT_NE(provider, nullptr);
    const auto resolved = provider->Resolve(world->GetRuntimeId());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<IWeatherSession>>(resolved));
    const auto snapshot = std::get<std::shared_ptr<IWeatherSession>>(resolved)->AcquireSnapshot();
    ASSERT_NE(snapshot, nullptr);
    ASSERT_EQ(snapshot->volumes.size(), 1u);

    WeatherState outside, inside;
    ASSERT_FALSE(snapshot->Sample({0.f, 0.f, 0.f}, outside));
    ASSERT_FALSE(snapshot->Sample({30.f, 0.f, 0.f}, inside));
    EXPECT_FLOAT_EQ(outside.rainRate, 0.f);
    EXPECT_FLOAT_EQ(inside.rainRate, 0.5f);
    EXPECT_FLOAT_EQ(inside.cloudCoverage, 0.9f);

    // Disabling the volume removes it from the published snapshot on next PreTick.
    settings.enabled = false;
    ASSERT_TRUE(volume->SetSettings(settings));
    world->Tick(0.1f);
    const auto afterDisable = std::get<std::shared_ptr<IWeatherSession>>(resolved)->AcquireSnapshot();
    ASSERT_NE(afterDisable, nullptr);
    EXPECT_TRUE(afterDisable->volumes.empty());
}

int main(int argc, char **argv)
{
    testing::InitGoogleTest(&argc, argv);
    sky::content::RegisterContentAssets(sky::SerializationContext::Get());
    RegisterWeatherMetadata(SerializationContext::Get());
    WeatherVolumeComponent::Reflect(SerializationContext::Get());
    SerializationContext::Get()->Register<WeatherReader>("WeatherTestReader");
    return RUN_ALL_TESTS();
}
