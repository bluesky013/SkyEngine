#include <content/assets/WorldSource.h>
#include <framework/world/WorldDesc.h>
#include <framework/world/WorldStreaming.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>

#include <sstream>

using namespace sky;
namespace {
    class WorldSourceConfigTest : public testing::Test {
        void SetUp() override
        {
            WorldSubSystemRegistry::Get().Clear();
        }
        void TearDown() override
        {
            WorldSubSystemRegistry::Get().Clear();
        }
    };
    WorldSubSystemRegistration MakeRegistration(int)
    {
        WorldSubSystemRegistration registration;
        registration.factory = [](World &, const Any &) { return std::make_unique<IWorldSubSystem>(); };
        return registration;
    }
} // namespace

TEST_F(WorldSourceConfigTest, MissingJsonConfigUsesRegisteredDefault)
{
    auto registration              = MakeRegistration(1);
    registration.configType        = TypeInfoObj<int32_t>::Get()->RtInfo();
    registration.makeDefaultConfig = [] { return Any(int32_t{17}); };
    ASSERT_TRUE(WorldSubSystemRegistry::Get().Register(Name("Test"), std::move(registration)));
    std::istringstream text(R"({"actors":[],"subSystems":[{"name":"Test","enabled":true}]})");
    IStreamArchive     stream(text);
    JsonInputArchive   archive(stream);
    WorldPtr           world = World::CreateWorld();
    std::string        error;
    ASSERT_TRUE(LoadWorldJson(archive, world, error)) << error;
    ASSERT_TRUE(world->GetWorldDesc());
    const auto *config = world->GetWorldDesc()->subSystems.front().config.GetAsConst<int32_t>();
    ASSERT_TRUE(config);
    EXPECT_EQ(*config, 17);
}

TEST_F(WorldSourceConfigTest, MissingJsonConfigWithoutValidDefaultReturnsError)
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
        std::string        error;
        EXPECT_FALSE(LoadWorldJson(archive, world, error));
        EXPECT_NE(error.find("Missing World subsystem config"), std::string::npos);
        EXPECT_EQ(world->GetWorldDesc(), nullptr);
        WorldSubSystemRegistry::Get().Unregister(Name("Test"));
    }
}

TEST_F(WorldSourceConfigTest, HeaderScalarErrorsCannotUseTheMissingConfigDefault)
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
        std::string        error;
        EXPECT_FALSE(LoadWorldJson(archive, world, error));
        EXPECT_FALSE(archive.GetError().empty());
        EXPECT_EQ(error, archive.GetError());
        EXPECT_EQ(world->GetWorldDesc(), nullptr);
    }
}

TEST_F(WorldSourceConfigTest, FailedSourceLoadPreservesTheExistingWorld)
{
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    const auto *actor    = world->CreateActor();
    ASSERT_NE(actor, nullptr);
    std::istringstream text(R"({"actors":[],"subSystems":[{"name":"invalid","enabled":[true]}]})");
    IStreamArchive     input(text);
    JsonInputArchive   archive(input);
    std::string        error;
    EXPECT_FALSE(LoadWorldJson(archive, world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    ASSERT_EQ(world->GetActors().size(), 1u);
    EXPECT_EQ(world->GetActors().front().get(), actor);
    EXPECT_FALSE(error.empty());
}

TEST_F(WorldSourceConfigTest, CellTargetsCheckTheExternalIntegerBeforeNarrowing)
{
    for (const uint32_t target : {2u, 3u, 256u, 0xffffffffu}) {
        SCOPED_TRACE(target);
        WorldPtr           world    = World::CreateWorld();
        const auto         previous = world;
        std::istringstream text(std::string(R"({"actors":[],"subSystems":[],"cells":[{"uuid":")") + Uuid::Create().ToString() +
                                R"(","actors":[],"initialTarget":)" + std::to_string(target) + "}]}");
        IStreamArchive     input(text);
        JsonInputArchive   archive(input);
        std::string        error;
        const bool         valid = target < static_cast<uint32_t>(WorldCellTarget::END);
        EXPECT_EQ(LoadWorldJson(archive, world, error), valid);
        if (!valid) {
            EXPECT_EQ(world.Get(), previous.Get());
            EXPECT_FALSE(error.empty());
        } else {
            EXPECT_NE(world.Get(), previous.Get());
            EXPECT_TRUE(error.empty());
        }
    }
}
