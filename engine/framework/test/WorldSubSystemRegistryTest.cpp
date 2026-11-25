//
// Created on 2026/10/07.
//

#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <gtest/gtest.h>

#include <sstream>
#include <string>
#include <vector>

using namespace sky;

namespace {

    struct TestSubSystem : IWorldSubSystem {
        int marker = 0;
    };

    struct SimSubSystem : IWorldSubSystem {
        int  starts = 0;
        int  stops  = 0;
        void StartSimulation() override
        {
            ++starts;
        }
        void StopSimulation() override
        {
            ++stops;
        }
    };

    std::vector<Name> *gAttachOrder = nullptr;

    struct OrderedSubSystem : IWorldSubSystem {
        Name tag;
        explicit OrderedSubSystem(Name inTag) : tag(inTag)
        {
        }
        void OnAttachToWorld(World &) override
        {
            if (gAttachOrder != nullptr) {
                gAttachOrder->push_back(tag);
            }
        }
    };

    class WorldSubSystemRegistryTest : public ::testing::Test {
    protected:
        void SetUp() override
        {
            WorldSubSystemRegistry::Get().Clear();
            gAttachOrder = nullptr;
        }
        void TearDown() override
        {
            WorldSubSystemRegistry::Get().Clear();
            gAttachOrder = nullptr;
        }
    };

    WorldSubSystemRegistration MakeRegistration(int marker)
    {
        return WorldSubSystemRegistration{
            [marker](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> {
                auto sub    = std::make_unique<TestSubSystem>();
                sub->marker = marker;
                return sub;
            },
            nullptr,
            {},
            {},
        };
    }

} // namespace

TEST_F(WorldSubSystemRegistryTest, MissingJsonConfigUsesRegisteredDefault)
{
    auto registration              = MakeRegistration(1);
    registration.configType        = TypeInfoObj<int32_t>::Get()->RtInfo();
    registration.makeDefaultConfig = [] { return Any(int32_t{17}); };
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("Test"), std::move(registration)));
    std::istringstream text(R"({"actors":[],"subSystems":[{"name":"Test","enabled":true}]})");
    IStreamArchive     stream(text);
    JsonInputArchive   archive(stream);
    WorldPtr           world = World::CreateWorld();
    ASSERT_TRUE(world->LoadJson(archive)) << world->GetLastError();
    ASSERT_TRUE(world->GetWorldDesc());
    const auto *config = world->GetWorldDesc()->subSystems.front().config.GetAsConst<int32_t>();
    ASSERT_TRUE(config);
    EXPECT_EQ(*config, 17);
}

TEST_F(WorldSubSystemRegistryTest, MissingJsonConfigWithoutValidDefaultReturnsError)
{
    for (bool wrongType : {false, true}) {
        auto registration       = MakeRegistration(1);
        registration.configType = TypeInfoObj<int32_t>::Get()->RtInfo();
        if (wrongType)
            registration.makeDefaultConfig = [] { return Any(1.f); };
        ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("Test"), std::move(registration)));
        std::istringstream text(R"({"actors":[],"subSystems":[{"name":"Test","enabled":true}]})");
        IStreamArchive     stream(text);
        JsonInputArchive   archive(stream);
        WorldPtr           world = World::CreateWorld();
        EXPECT_FALSE(world->LoadJson(archive));
        EXPECT_NE(world->GetLastError().find("Missing World subsystem config"), std::string::npos);
        EXPECT_EQ(world->GetWorldDesc(), nullptr);
        WorldSubSystemRegistry::Get().Unregister(Name("Test"));
    }
}

TEST_F(WorldSubSystemRegistryTest, HeaderScalarErrorsCannotUseTheMissingConfigDefault)
{
    auto registration              = MakeRegistration(1);
    registration.configType        = TypeInfoObj<int32_t>::Get()->RtInfo();
    registration.makeDefaultConfig = [] { return Any(int32_t{17}); };
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("Test"), std::move(registration)));
    for (const char *entry :
         {R"({"name":["Test"],"enabled":true})", R"({"name":"Test","enabled":[true]})", R"({"name":"Test","enabled":[true,false]})"}) {
        SCOPED_TRACE(entry);
        std::istringstream text(std::string("{\"actors\":[],\"subSystems\":[") + entry + "]}");
        IStreamArchive     stream(text);
        JsonInputArchive   archive(stream);
        WorldPtr           world = World::CreateWorld();
        EXPECT_FALSE(world->LoadJson(archive));
        EXPECT_FALSE(archive.GetError().empty());
        EXPECT_EQ(world->GetLastError(), archive.GetError());
        EXPECT_EQ(world->GetWorldDesc(), nullptr);
    }
}

TEST_F(WorldSubSystemRegistryTest, RegisterRejectsDuplicateOwner)
{
    auto &registry = WorldSubSystemRegistry::Get();
    EXPECT_TRUE(registry.Register(Name("Test"), MakeRegistration(1)));
    EXPECT_TRUE(registry.IsRegistered(Name("Test")));
    EXPECT_NE(registry.GetRegistration(Name("Test")), nullptr);

    // A second owner cannot replace a live registration.
    EXPECT_FALSE(registry.Register(Name("Test"), MakeRegistration(2)));

    WorldPtr                         world = World::CreateWorld();
    std::unique_ptr<IWorldSubSystem> sub   = registry.Create(Name("Test"), *world, Any{});
    ASSERT_NE(sub, nullptr);
    EXPECT_EQ(static_cast<TestSubSystem *>(sub.get())->marker, 1);

    EXPECT_EQ(registry.Create(Name("Missing"), *world, Any{}), nullptr);
}

TEST_F(WorldSubSystemRegistryTest, BuildCreatesFromDescInOrder)
{
    auto &registry = WorldSubSystemRegistry::Get();
    registry.Register(Name("A"),
                      WorldSubSystemRegistration{
                          [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return std::make_unique<OrderedSubSystem>(Name("A")); },
                          nullptr,
                          {},
                          {},
                      });
    registry.Register(Name("B"),
                      WorldSubSystemRegistration{
                          [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return std::make_unique<OrderedSubSystem>(Name("B")); },
                          nullptr,
                          {},
                          {},
                      });

    std::vector<Name> order;
    gAttachOrder = &order;

    WorldDesc desc;
    desc.subSystems.push_back(WorldSubSystemDesc{Name("A"), Any{}, true});
    desc.subSystems.push_back(WorldSubSystemDesc{Name("B"), Any{}, true});

    WorldPtr world = World::CreateWorld();
    world->Build(desc);

    EXPECT_NE(world->GetSubSystem(Name("A")), nullptr);
    EXPECT_NE(world->GetSubSystem(Name("B")), nullptr);
    EXPECT_EQ(world->GetSubSystem(Name("Unknown")), nullptr);

    ASSERT_EQ(order.size(), 2u);
    EXPECT_TRUE(order[0] == Name("A"));
    EXPECT_TRUE(order[1] == Name("B"));
}

TEST_F(WorldSubSystemRegistryTest, BuildRejectsDuplicateDescriptor)
{
    auto &registry = WorldSubSystemRegistry::Get();
    registry.Register(Name("A"), MakeRegistration(1));

    WorldPtr world = World::CreateWorld();
    world->AddSubSystem(Name("A"), new TestSubSystem()); // pre-existing

    WorldDesc desc;
    desc.subSystems.push_back(WorldSubSystemDesc{Name("A"), Any{}, false}); // disabled
    desc.subSystems.push_back(WorldSubSystemDesc{Name("A"), Any{}, true});  // duplicate -> skip

    EXPECT_FALSE(world->Build(desc));
    EXPECT_NE(world->GetSubSystem(Name("A")), nullptr);
}

TEST_F(WorldSubSystemRegistryTest, StartStopSimulationIteratesSubsystems)
{
    auto &registry = WorldSubSystemRegistry::Get();
    registry.Register(
        Name("A"), WorldSubSystemRegistration{
                       [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return std::make_unique<SimSubSystem>(); }, nullptr, {}, {}});

    WorldDesc desc;
    desc.subSystems.push_back(WorldSubSystemDesc{Name("A"), Any{}, true});

    WorldPtr world = World::CreateWorld();
    world->Build(desc);
    world->StartSimulation();
    world->StopSimulation();

    auto *sub = static_cast<SimSubSystem *>(world->GetSubSystem(Name("A")));
    ASSERT_NE(sub, nullptr);
    EXPECT_EQ(sub->starts, 1);
    EXPECT_EQ(sub->stops, 1);
}

TEST_F(WorldSubSystemRegistryTest, BuildValidatesConfig)
{
    auto &registry = WorldSubSystemRegistry::Get();
    registry.Register(Name("A"), WorldSubSystemRegistration{
                                     [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return std::make_unique<TestSubSystem>(); },
                                     nullptr,
                                     {},
                                     [](const Any &, std::string &error) {
                                         error.clear();
                                         return true; // accept
                                     },
                                 });

    WorldDesc desc;
    desc.subSystems.push_back(WorldSubSystemDesc{Name("A"), Any{}, true});

    WorldPtr world = World::CreateWorld();
    world->Build(desc);
    EXPECT_NE(world->GetSubSystem(Name("A")), nullptr);
}

TEST_F(WorldSubSystemRegistryTest, FailedInitializationDoesNotPublishAnySubsystem)
{
    auto &registry = WorldSubSystemRegistry::Get();
    ASSERT_TRUE(registry.Register(Name("A"), MakeRegistration(1)));
    WorldDesc desc;
    desc.subSystems = {{Name("A"), {}, true}, {Name("Missing"), {}, true}};
    WorldPtr world  = World::CreateWorld();
    EXPECT_FALSE(world->Build(desc));
    EXPECT_NE(world->GetLastError().find("Missing"), std::string::npos);
    EXPECT_EQ(world->GetSubSystem(Name("A")), nullptr);
    WorldSubSystemRegistration failing;
    failing.factory = [](World &, const Any &) -> std::unique_ptr<IWorldSubSystem> { return {}; };
    ASSERT_TRUE(registry.Register(Name("Missing"), std::move(failing)));
    EXPECT_FALSE(world->Build(desc));
    EXPECT_EQ(world->GetSubSystem(Name("A")), nullptr);
    registry.Unregister(Name("Missing"));
    auto invalid     = MakeRegistration(2);
    invalid.validate = [](const Any &, std::string &error) {
        error = "invalid test config";
        return false;
    };
    ASSERT_TRUE(registry.Register(Name("Missing"), std::move(invalid)));
    EXPECT_FALSE(world->Build(desc));
    EXPECT_NE(world->GetLastError().find("invalid test config"), std::string::npos);
    EXPECT_EQ(world->GetSubSystem(Name("A")), nullptr);
    desc.subSystems.pop_back();
    ASSERT_TRUE(world->Build(desc));
    auto *original                  = world->GetSubSystem(Name("A"));
    desc.subSystems.front().enabled = false;
    EXPECT_FALSE(world->Build(desc));
    EXPECT_EQ(world->GetSubSystem(Name("A")), original);
}
