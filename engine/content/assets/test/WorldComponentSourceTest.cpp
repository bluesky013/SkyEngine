#include <content/assets/WorldSource.h>

#include "ComponentTestTypes.h"

TEST_F(ComponentTest, ActorTest)
{
    WorldPtr pWorld = World::CreateWorld();
    auto    &world  = *pWorld;

    auto   id    = Uuid::CreateWithSeed(0);
    Actor *actor = world.CreateActor(id);

    {
        auto *comp = actor->AddComponent<TestComponent>();
        comp->SetA(1);
        comp->SetB(2.f);

        ASSERT_EQ(comp->GetA(), 1);
        ASSERT_EQ(comp->GetB(), 2.f);
    }

    {
        auto *comp = actor->GetComponent<TestComponent>();
        comp->SetA(1);
        comp->SetB(2.f);

        ASSERT_EQ(comp->GetA(), 1);
        ASSERT_EQ(comp->GetB(), 2.f);
    }

    {
        auto *comp = actor->GetComponent<TransformComponent>();
        comp->SetLocalRotationEuler(VEC3_ZERO);
        comp->SetLocalTranslation(Vector3(1.f, 2.f, 3.f));
        comp->SetLocalScale(Vector3(4.f, 5.f, 6.f));
    }

    {
        std::ofstream     stream((std::filesystem::temp_directory_path() / "ActorTest.json").string());
        OStreamArchive    streamArchive(stream);
        JsonOutputArchive archive(streamArchive);

        SaveWorldJson(world, archive);
    }

    {
        actor->RemoveComponent<TestComponent>();
        auto *comp = actor->GetComponent<TestComponent>();
        ASSERT_EQ(comp, nullptr);

        actor->RemoveComponent(Uuid{});

        world.DetachFromWorld(actor);
    }

    {
        std::ifstream    stream((std::filesystem::temp_directory_path() / "ActorTest.json").string());
        IStreamArchive   streamArchive(stream);
        JsonInputArchive archive(streamArchive);

        std::string error;
        ASSERT_TRUE(LoadWorldJson(archive, pWorld, error)) << error;
        ASSERT_TRUE(pWorld->Build(*pWorld->GetMutableWorldDesc()));

        auto tActor = pWorld->GetActorByUuid(id);
        ASSERT_NE(tActor, nullptr);

        auto *comp = tActor->GetComponent<TestComponent>();
        ASSERT_NE(tActor, nullptr);
        ASSERT_EQ(comp->GetA(), 1);
        ASSERT_EQ(comp->GetB(), 2.f);
    }
}

TEST_F(ComponentTest, SaveLoadPreservesHierarchy)
{
    Uuid parentId = Uuid::CreateWithSeed(101);
    Uuid childId  = Uuid::CreateWithSeed(102);
    auto path     = (std::filesystem::temp_directory_path() / "ComponentHierarchyTest.json").string();

    {
        WorldPtr pWorld = World::CreateWorld();
        auto     parent = pWorld->CreateActor(parentId);
        auto     child  = pWorld->CreateActor(childId);

        parent->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3(10.f, 0.f, 0.f));
        auto *ct = child->GetComponent<TransformComponent>();
        ct->SetLocalTranslation(Vector3(1.f, 0.f, 0.f));
        ct->SetParentPreserveLocal(parent->GetComponent<TransformComponent>());

        std::ofstream     stream(path);
        OStreamArchive    streamArchive(stream);
        JsonOutputArchive archive(streamArchive);
        SaveWorldJson(*pWorld, archive);
    }

    {
        WorldPtr         pWorld = World::CreateWorld();
        std::ifstream    stream(path);
        IStreamArchive   streamArchive(stream);
        JsonInputArchive archive(streamArchive);
        std::string      error;
        ASSERT_TRUE(LoadWorldJson(archive, pWorld, error)) << error;
        ASSERT_TRUE(pWorld->Build(*pWorld->GetMutableWorldDesc()));

        auto loadedChild = pWorld->GetActorByUuid(childId);
        ASSERT_NE(loadedChild, nullptr);

        auto *ct = loadedChild->GetComponent<TransformComponent>();
        ASSERT_NE(ct, nullptr);
        ExpectTranslation(ct->GetLocalTransform(), 1.f, 0.f, 0.f);
        ExpectTranslation(ct->GetWorldTransform(), 11.f, 0.f, 0.f);
    }
}

TEST_F(ComponentTest, DeterministicSerializationOrder)
{
    WorldPtr pWorld = World::CreateWorld();
    auto     actor  = pWorld->CreateActor();
    actor->AddComponent<TestComponent>();
    actor->AddComponent<LifecycleComponent>();

    std::string first;
    std::string second;
    {
        std::ostringstream stream;
        OStreamArchive     streamArchive(stream);
        JsonOutputArchive  archive(streamArchive);
        SaveWorldJson(*pWorld, archive);
        first = stream.str();
    }
    {
        std::ostringstream stream;
        OStreamArchive     streamArchive(stream);
        JsonOutputArchive  archive(streamArchive);
        SaveWorldJson(*pWorld, archive);
        second = stream.str();
    }
    ASSERT_EQ(first, second);
}

TEST_F(ComponentTest, SkipMetadataOnlyComponentsHonorsRegistrationAndDuplicates)
{
    const Uuid metadataOnlyId = Uuid::CreateFromString("11111111-2222-3333-4444-555555555555");
    const Uuid unknownId      = Uuid::CreateFromString("66666666-7777-8888-9999-AAAAAAAAAAAA");
    auto      *factory        = ComponentFactory::Get();
    if (!factory->GetPersistentDataType(metadataOnlyId)) {
        ASSERT_TRUE(factory->RegisterPersistentDataType(metadataOnlyId, TypeInfoObj<TransformData>::Get()->RtInfo()));
    }

    const std::string actorId = Uuid::CreateWithSeed(901).ToString();
    const std::string validJson =
        "{\"actors\":[{\"uuid\":\"" + actorId + "\",\"name\":\"HeadlessActor\",\"components\":[{\"type\":\"" +
        metadataOnlyId.ToString() + "\",\"data\":{}}]}],\"subSystems\":[]}";
    {
        std::istringstream stream(validJson);
        IStreamArchive     streamArchive(stream);
        JsonInputArchive   archive(streamArchive);
        WorldPtr           world;
        std::string        error;
        EXPECT_FALSE(LoadWorldJson(archive, world, error, false));
    }
    {
        std::istringstream stream(validJson);
        IStreamArchive     streamArchive(stream);
        JsonInputArchive   archive(streamArchive);
        WorldPtr           world;
        std::string        error;
        ASSERT_TRUE(LoadWorldJson(archive, world, error, true)) << error;
        ASSERT_NE(world, nullptr);
        ASSERT_NE(world->GetActorByUuid(Uuid::CreateWithSeed(901)), nullptr);
    }

    const std::string unknownJson =
        "{\"actors\":[{\"uuid\":\"" + actorId + "\",\"name\":\"BadActor\",\"components\":[{\"type\":\"" +
        unknownId.ToString() + "\",\"data\":{}}]}],\"subSystems\":[]}";
    {
        std::istringstream stream(unknownJson);
        IStreamArchive     streamArchive(stream);
        JsonInputArchive   archive(streamArchive);
        WorldPtr           world;
        std::string        error;
        EXPECT_FALSE(LoadWorldJson(archive, world, error, true));
    }

    const std::string duplicateJson =
        "{\"actors\":[{\"uuid\":\"" + actorId + "\",\"name\":\"DupActor\",\"components\":[{\"type\":\"" +
        metadataOnlyId.ToString() + "\",\"data\":{}},{\"type\":\"" + metadataOnlyId.ToString() +
        "\",\"data\":{}}]}],\"subSystems\":[]}";
    {
        std::istringstream stream(duplicateJson);
        IStreamArchive     streamArchive(stream);
        JsonInputArchive   archive(streamArchive);
        WorldPtr           world;
        std::string        error;
        EXPECT_FALSE(LoadWorldJson(archive, world, error, true));
    }
}
