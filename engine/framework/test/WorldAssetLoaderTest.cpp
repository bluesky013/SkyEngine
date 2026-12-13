#include <framework/interface/Interface.h>
#include <framework/world/IWorldAssetLoader.h>
#include <framework/world/World.h>
#include <framework/world/WorldDesc.h>
#include <gtest/gtest.h>

using namespace sky;

TEST(WorldAssetLoaderTest, MissingServicePreservesExistingWorld)
{
    ASSERT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    std::string error;
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_NE(error.find("unavailable"), std::string::npos);
}

TEST(WorldAssetLoaderTest, FailedProviderCannotPublishItsCandidate)
{
    class FailingLoader final : public IWorldAssetLoader {
    public:
        bool Load(std::string_view, WorldPtr &out, std::string &error) const override
        {
            out   = World::CreateWorld();
            error = "injected load failure";
            return false;
        }
    } loader;
    auto *service = Interface<IWorldAssetLoader>::Get();
    ASSERT_EQ(service->GetApi(), nullptr);
    struct Registration {
        ~Registration()
        {
            Interface<IWorldAssetLoader>::Get()->UnRegister();
        }
    } registration;
    service->Register(loader);
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    std::string error;
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_EQ(error, "injected load failure");
}

TEST(WorldAssemblyTest, InitialActorValidationPreservesOwnershipAndBuildIsRequired)
{
    WorldPtr                            world = World::CreateWorld();
    const auto                          id    = Uuid::Create();
    std::vector<std::unique_ptr<Actor>> actors;
    actors.push_back(std::make_unique<Actor>(id));
    actors.push_back(std::make_unique<Actor>(id));
    const auto *first = actors.front().get();
    EXPECT_FALSE(world->SetInitialActors(actors));
    ASSERT_EQ(actors.size(), 2u);
    EXPECT_EQ(actors.front().get(), first);
    EXPECT_TRUE(world->GetActors().empty());
    actors.pop_back();
    ASSERT_TRUE(world->SetInitialActors(actors));
    EXPECT_TRUE(actors.empty());
    EXPECT_EQ(world->GetActorByUuid(id), first);
    EXPECT_EQ(first->GetWorld(), nullptr);
    ASSERT_TRUE(world->Build(WorldDesc{}));
    EXPECT_EQ(first->GetWorld(), world.Get());
    std::vector<std::unique_ptr<Actor>> next;
    next.push_back(std::make_unique<Actor>(Uuid::Create()));
    EXPECT_FALSE(world->SetInitialActors(next));
    EXPECT_EQ(next.size(), 1u);
}
