#include "ComponentTestTypes.h"

// TEST_F(ComponentTest, ActorHierarchy)
//{
//     {
//         std::unique_ptr<World> world(World::CreateWorld());
//
//         auto *actor1 = world->CreateActor();
//         auto *actor2 = world->CreateActor();
//         auto *actor3 = world->CreateActor();
//
//         actor3->SetParent(actor1);
//         ASSERT_EQ(actor1->GetChildren()[0], actor3);
//         ASSERT_EQ(actor2->GetChildren().size(), 0);
//         ASSERT_EQ(actor3->GetParent(), actor1);
//
//         actor3->SetParent(actor2);
//         ASSERT_EQ(actor1->GetChildren().size(), 0);
//         ASSERT_EQ(actor2->GetChildren()[0], actor3);
//         ASSERT_EQ(actor3->GetParent(), actor2);
//     }
//
//     {
//         std::unique_ptr<World> world(World::CreateWorld());
//
//         auto *actor1 = world->CreateActor();
//         auto *actor2 = world->CreateActor();
//         auto *actor3 = world->CreateActor();
//
//         actor2->SetParent(actor1);
//         actor3->SetParent(actor2);
//
//         world->DestroyActor(actor1);
//         ASSERT_EQ(actor2->GetChildren()[0], actor3);
//         ASSERT_EQ(actor2->GetParent(), world->GetRoot());
//         ASSERT_EQ(actor3->GetParent(), actor2);
//     }
//
// }

TEST_F(ComponentTest, TransformComponentTest)
{
    TransformComponent transformComponent;
    SetValue(transformComponent, "scale", Vector3(1, 1, 1));
    SetValue(transformComponent, "rotation", Vector3(0, 0, 0));
    SetValue(transformComponent, "translation", Vector3(1, 2, 3));

    const auto &data = transformComponent.GetData();
    ASSERT_EQ(data.local.scale.x, 1.f);
    ASSERT_EQ(data.local.scale.y, 1.f);
    ASSERT_EQ(data.local.scale.z, 1.f);

    ASSERT_EQ(data.local.rotation.x, 0.f);
    ASSERT_EQ(data.local.rotation.y, 0.f);
    ASSERT_EQ(data.local.rotation.z, 0.f);
    ASSERT_EQ(data.local.rotation.w, 1.f);

    ASSERT_EQ(data.local.translation.x, 1.f);
    ASSERT_EQ(data.local.translation.y, 2.f);
    ASSERT_EQ(data.local.translation.z, 3.f);
}

TEST_F(ComponentTest, RemoveComponentDetaches)
{
    LifecycleComponent::AttachCount = 0;
    LifecycleComponent::DetachCount = 0;

    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   actor = pWorld->CreateActor();

    auto *comp = actor->AddComponent<LifecycleComponent>();
    ASSERT_NE(comp, nullptr);
    ASSERT_EQ(LifecycleComponent::AttachCount, 1);

    actor->RemoveComponent<LifecycleComponent>();
    ASSERT_EQ(LifecycleComponent::DetachCount, 1);
    ASSERT_EQ(actor->GetComponent<LifecycleComponent>(), nullptr);
}

TEST_F(ComponentTest, UnknownComponentTypeIsSafe)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   actor = pWorld->CreateActor();

    ASSERT_EQ(actor->AddComponent(Uuid::Create()), nullptr);
    actor->RemoveComponent(Uuid::Create());
}

TEST_F(ComponentTest, RejectedRemovalPreservesComponentsAndWholeActorCanDetach)
{
    LifecycleComponent::AttachCount = 0;
    LifecycleComponent::DetachCount = 0;
    std::unique_ptr<World> world(World::CreateWorld());
    auto                  *actor     = world->CreateActor();
    auto                  *component = actor->AddComponent<LifecycleComponent>();
    auto                  *guard     = actor->AddComponent<ComponentRemovalGuard>();
    ASSERT_TRUE(component);
    ASSERT_TRUE(guard);
    guard->protectedType = component->GetTypeId();

    EXPECT_FALSE(actor->DetachComponent(component->GetTypeId()));
    EXPECT_FALSE(actor->RemoveComponent<LifecycleComponent>());
    EXPECT_EQ(actor->GetLastError(), "Component is required by a sibling");
    EXPECT_EQ(actor->GetComponent<LifecycleComponent>(), component);
    EXPECT_EQ(actor->GetComponent<ComponentRemovalGuard>(), guard);
    EXPECT_EQ(component->GetActor(), actor);
    EXPECT_EQ(LifecycleComponent::DetachCount, 0);

    auto detached = world->DetachFromWorld(actor);
    ASSERT_TRUE(detached);
    EXPECT_EQ(LifecycleComponent::DetachCount, 1);
    EXPECT_FALSE(detached->RemoveComponent<LifecycleComponent>());
    EXPECT_TRUE(detached->RemoveComponent<ComponentRemovalGuard>());
    EXPECT_TRUE(detached->RemoveComponent<LifecycleComponent>());
    EXPECT_EQ(LifecycleComponent::DetachCount, 1);
    EXPECT_TRUE(detached->GetLastError().empty());
}

TEST_F(ComponentTest, WorldResetDetaches)
{
    LifecycleComponent::AttachCount = 0;
    LifecycleComponent::DetachCount = 0;

    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   actor = pWorld->CreateActor();
    actor->AddComponent<LifecycleComponent>();
    ASSERT_EQ(LifecycleComponent::DetachCount, 0);

    pWorld->Reset();
    ASSERT_EQ(LifecycleComponent::DetachCount, 1);
}

TEST_F(ComponentTest, DetachReattachKeepsSingleEntry)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                  *actor = pWorld->CreateActor();
    ASSERT_EQ(pWorld->GetActors().size(), 1u);

    auto owned = pWorld->DetachFromWorld(actor);
    ASSERT_NE(owned, nullptr);
    ASSERT_EQ(pWorld->GetActors().size(), 0u);

    pWorld->AttachToWorld(std::move(owned));
    ASSERT_EQ(pWorld->GetActors().size(), 1u);
}

TEST_F(ComponentTest, LocalSetDoesNotCompoundGlobal)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   parent = pWorld->CreateActor();
    auto                   child  = pWorld->CreateActor();

    auto *pt = parent->GetComponent<TransformComponent>();
    auto *ct = child->GetComponent<TransformComponent>();

    pt->SetLocalTranslation(Vector3(5.f, 0.f, 0.f));

    ct->SetLocalTranslation(Vector3(1.f, 0.f, 0.f));
    ct->SetParentPreserveLocal(pt);
    ExpectTranslation(ct->GetWorldTransform(), 6.f, 0.f, 0.f);

    ct->SetLocalTranslation(Vector3(2.f, 0.f, 0.f));
    ExpectTranslation(ct->GetWorldTransform(), 7.f, 0.f, 0.f);
}

TEST_F(ComponentTest, ParentMovePropagatesToChild)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   parent = pWorld->CreateActor();
    auto                   child  = pWorld->CreateActor();

    auto *pt = parent->GetComponent<TransformComponent>();
    auto *ct = child->GetComponent<TransformComponent>();

    ct->SetLocalTranslation(Vector3(1.f, 0.f, 0.f));
    ct->SetParentPreserveLocal(pt);

    pt->SetLocalTranslation(Vector3(10.f, 0.f, 0.f));
    ExpectTranslation(ct->GetWorldTransform(), 11.f, 0.f, 0.f);
}

TEST_F(ComponentTest, ReparentPreservesWorld)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   parent = pWorld->CreateActor();
    auto                   child  = pWorld->CreateActor();

    parent->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3(10.f, 0.f, 0.f));

    auto *ct = child->GetComponent<TransformComponent>();
    ct->SetLocalTranslation(Vector3(1.f, 0.f, 0.f));
    ExpectTranslation(ct->GetWorldTransform(), 1.f, 0.f, 0.f);

    child->SetParent(parent);
    ExpectTranslation(ct->GetWorldTransform(), 1.f, 0.f, 0.f);
    ExpectTranslation(ct->GetLocalTransform(), -9.f, 0.f, 0.f);
}

TEST_F(ComponentTest, CycleIsRejected)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    auto                   a1 = pWorld->CreateActor();
    auto                   a2 = pWorld->CreateActor();

    auto *t1 = a1->GetComponent<TransformComponent>();
    auto *t2 = a2->GetComponent<TransformComponent>();

    t2->SetParentPreserveLocal(t1);
    ASSERT_EQ(t2->GetParent(), t1);

    t1->SetParentPreserveLocal(t2);
    ASSERT_EQ(t1->GetParent(), nullptr);
}

TEST_F(ComponentTest, ReflectionReplicatedFlag)
{
    const auto &typeId     = TypeInfoObj<TestComponent>::Get()->RtInfo()->registeredId;
    const auto &dataTypeId = TypeInfoObj<TestComponentData>::Get()->RtInfo()->registeredId;

    auto *memberA = GetTypeMember("a", typeId);
    auto *memberB = GetTypeMember("b", typeId);
    ASSERT_NE(memberA, nullptr);
    ASSERT_NE(memberB, nullptr);
    EXPECT_TRUE(IsReplicated(*memberA));
    EXPECT_FALSE(IsReplicated(*memberB));

    // The flag lives on the component accessor node, not the data struct node.
    auto *dataA = GetTypeMember("a", dataTypeId);
    ASSERT_NE(dataA, nullptr);
    EXPECT_FALSE(IsReplicated(*dataA));
}

TEST_F(ComponentTest, ActorLookupConsistentAfterDetach)
{
    std::unique_ptr<World> pWorld(World::CreateWorld());
    Uuid                   idA = Uuid::CreateWithSeed(201);
    Uuid                   idB = Uuid::CreateWithSeed(202);
    Uuid                   idC = Uuid::CreateWithSeed(203);

    pWorld->CreateActor(idA);
    auto b = pWorld->CreateActor(idB);
    pWorld->CreateActor(idC);

    pWorld->DetachFromWorld(b);

    ASSERT_EQ(pWorld->GetActors().size(), 2u);
    ASSERT_NE(pWorld->GetActorByUuid(idA), nullptr);
    ASSERT_EQ(pWorld->GetActorByUuid(idB), nullptr);
    ASSERT_NE(pWorld->GetActorByUuid(idC), nullptr);

    pWorld->CreateActor(idB);
    ASSERT_NE(pWorld->GetActorByUuid(idB), nullptr);
}

TEST_F(ComponentTest, ReflectedDataCannotBeConstructedAsAComponent)
{
    Actor      actor(Uuid::Create());
    const auto dataId = TypeInfo<TestComponentData>::RegisteredId();
    EXPECT_EQ(actor.AddComponent(dataId), nullptr);
    EXPECT_EQ(actor.AddComponent(Uuid::Create()), nullptr);
    std::stringstream stream;
    stream << "{\"uuid\":\"" << Uuid::Create().ToString() << "\",\"name\":\"bad\",\"components\":[{\"type\":\"" << dataId.ToString()
           << "\",\"data\":{}}]}";
    IStreamArchive   input(stream);
    JsonInputArchive json(input);
    std::string      error;
    EXPECT_FALSE(actor.LoadJson(json, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(actor.GetComponents().empty());
}


TEST_F(ComponentTest, PersistentSchemaAndReferencesHaveOneAtomicRegistration)
{
    ComponentFactory factory;
    const auto       component = Uuid::Create();
    const auto      *schema    = TypeInfoObj<TestComponentData>::Get()->RtInfo();
    const auto       collect   = +[](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; };
    EXPECT_FALSE(factory.RegisterPersistentDataType(component, nullptr, collect));
    EXPECT_EQ(factory.GetPersistentDataType(component), nullptr);
    EXPECT_EQ(factory.GetPersistentAssetReferences(component), nullptr);
    ASSERT_TRUE(factory.RegisterPersistentDataType(component, schema, collect));
    EXPECT_EQ(factory.GetPersistentDataType(component), schema);
    EXPECT_EQ(factory.GetPersistentAssetReferences(component), collect);
    const auto different = +[](const void *, std::vector<ComponentAssetReference> &, std::string &) { return false; };
    EXPECT_FALSE(factory.RegisterPersistentDataType(component, TypeInfoObj<TransformData>::Get()->RtInfo(), different));
    EXPECT_FALSE(factory.RegisterPersistentDataType(component, schema, ComponentFactory::PersistentReferenceCollector{nullptr}));
    EXPECT_EQ(factory.GetPersistentDataType(component), schema);
    EXPECT_EQ(factory.GetPersistentAssetReferences(component), collect);
}

TEST_F(ComponentTest, ConflictingRuntimeSchemaCannotInstallReferenceCollector)
{
    ComponentFactory factory;
    factory.RegisterComponent<TestComponent>("Test");
    const auto component = TypeInfo<TestComponent>::RegisteredId();
    const auto collect   = +[](const void *, std::vector<ComponentAssetReference> &, std::string &) { return true; };
    EXPECT_FALSE(factory.RegisterPersistentDataType(component, TypeInfoObj<TransformData>::Get()->RtInfo(), collect));
    EXPECT_EQ(factory.GetPersistentDataType(component), TypeInfoObj<TestComponentData>::Get()->RtInfo());
    EXPECT_EQ(factory.GetPersistentAssetReferences(component), nullptr);
    EXPECT_TRUE(factory.RegisterPersistentDataType(component, TypeInfoObj<TestComponentData>::Get()->RtInfo(), collect));
    EXPECT_EQ(factory.GetPersistentAssetReferences(component), collect);
}

TEST_F(ComponentTest, FactorySupportsStrongAnchorRegistrationAndUnregistration)
{
    ComponentFactory factory;
    const auto       expectedId = MakeComponentTypeId(kSingleSourceComponentName);
    EXPECT_EQ(expectedId, TypeInfo<SingleSourceComponent>::RegisteredId());

    ASSERT_TRUE(factory.RegisterPersistentDataType<SingleSourceAssetData>(kSingleSourceComponentName, ValidateSingleSourceData));
    factory.RegisterComponent<SingleSourceComponent>(ComponentFactory::ComponentRegistration{{Name("TestSys")}, nullptr, {}});

    EXPECT_TRUE(factory.Contains(expectedId));
    const auto *info = factory.Find(expectedId);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->typeId, expectedId);
    EXPECT_EQ(info->requiredSubSystems.size(), 1u);
    EXPECT_EQ(factory.GetPersistentDataType(expectedId), TypeInfoObj<SingleSourceAssetData>::Get()->RtInfo());
    EXPECT_EQ(factory.GetPersistentDataValidator(expectedId), ValidateSingleSourceData);

    EXPECT_TRUE(factory.UnregisterComponent(expectedId));
    EXPECT_FALSE(factory.Contains(expectedId));
    EXPECT_EQ(factory.Find(expectedId), nullptr);
    EXPECT_FALSE(factory.UnregisterComponent(expectedId));
    // Persistent metadata remains independently registered until explicitly unregistered.
    EXPECT_EQ(factory.GetPersistentDataType(expectedId), TypeInfoObj<SingleSourceAssetData>::Get()->RtInfo());
    EXPECT_TRUE(factory.UnregisterPersistentDataType(expectedId));
    EXPECT_EQ(factory.GetPersistentDataType(expectedId), nullptr);
    EXPECT_FALSE(factory.UnregisterPersistentDataType(expectedId));
}

TEST_F(ComponentTest, ApplyPersistentDataValidatesMutatesAndBroadcastsChange)
{
    struct ChangeListener final : IComponentChangeEvent {
        uint32_t       events = 0;
        ComponentBase *last   = nullptr;
        std::string    field;
        void           OnComponentDataChanged(ComponentBase &component, std::string_view fieldName) override
        {
            ++events;
            last  = &component;
            field = std::string(fieldName);
        }
    };

    std::unique_ptr<World> world(World::CreateWorld());
    ChangeListener         listener;
    ComponentChangeEvent::Connect(world.get(), &listener);

    auto *actor = world->CreateActor();
    auto *comp  = actor->AddComponent<SingleSourceComponent>();
    ASSERT_NE(comp, nullptr);

    SingleSourceAssetData invalid{Uuid::Create(), -5, "bad"};
    std::string           error;
    EXPECT_FALSE(comp->ApplyPersistentData(&invalid, error, "count"));
    EXPECT_EQ(error, "count must be non-negative");
    EXPECT_EQ(comp->GetData().count, 0);
    EXPECT_EQ(comp->changeCount, 0u);
    EXPECT_EQ(listener.events, 0u);

    const Uuid            meshId = Uuid::Create();
    SingleSourceAssetData valid{meshId, 42, "hero"};
    error.clear();
    EXPECT_TRUE(comp->ApplyPersistentData(&valid, error, "count"));
    EXPECT_EQ(comp->GetData().mesh, meshId);
    EXPECT_EQ(comp->GetData().count, 42);
    EXPECT_EQ(comp->GetData().tag, "hero");
    EXPECT_EQ(comp->changeCount, 1u);
    EXPECT_EQ(comp->lastChangedField, "count");
    EXPECT_EQ(listener.events, 1u);
    EXPECT_EQ(listener.last, comp);
    EXPECT_EQ(listener.field, "count");

    ComponentChangeEvent::DisConnect(world.get(), &listener);
}

TEST_F(ComponentTest, CollectAssetReferencesUsesSingleSourcePersistentData)
{
    const Uuid            meshId = Uuid::Create();
    SingleSourceComponent comp;
    SingleSourceAssetData value{meshId, 1, "mesh"};
    std::string           error;
    ASSERT_TRUE(comp.ApplyPersistentData(&value, error));

    std::vector<ComponentAssetReference> onlineRefs;
    comp.CollectAssetReferences(onlineRefs);
    ASSERT_EQ(onlineRefs.size(), 1u);
    EXPECT_EQ(onlineRefs[0].uuid, meshId);
    EXPECT_EQ(onlineRefs[0].type, "Mesh");

    std::vector<ComponentAssetReference> offlineRefs;
    CollectPersistentAssetReferences(comp.GetPersistentDataType(), comp.GetPersistentData(), offlineRefs);
    ASSERT_EQ(offlineRefs.size(), 1u);
    EXPECT_EQ(offlineRefs[0].uuid, meshId);
    EXPECT_EQ(offlineRefs[0].type, "Mesh");
}

TEST_F(ComponentTest, OptInTickAndRollbackLeaveNoStaleEntries)
{
    std::unique_ptr<World> world(World::CreateWorld());
    auto                  *actor = world->CreateActor();

    auto *ticking = actor->AddComponent<OptInTickComponent>();
    auto *passive = actor->AddComponent<PassiveTickComponent>();
    ASSERT_NE(ticking, nullptr);
    ASSERT_NE(passive, nullptr);
    EXPECT_EQ(actor->AddComponent<FailingAttachTickComponent>(), nullptr);

    world->Tick(0.016f);
    EXPECT_EQ(ticking->tickCount, 1u);
    EXPECT_EQ(ticking->postTickCount, 1u);
    EXPECT_EQ(passive->tickCount, 0u);
    EXPECT_EQ(passive->postTickCount, 0u);

    auto detachedComp = actor->DetachComponent(ticking->GetTypeId());
    ASSERT_NE(detachedComp, nullptr);
    world->Tick(0.016f);
    EXPECT_EQ(ticking->tickCount, 1u);
    EXPECT_EQ(ticking->postTickCount, 1u);

    ASSERT_TRUE(actor->AttachComponent(detachedComp));
    world->Tick(0.016f);
    EXPECT_EQ(ticking->tickCount, 2u);
    EXPECT_EQ(ticking->postTickCount, 2u);

    auto detachedActor = world->DetachFromWorld(actor);
    ASSERT_NE(detachedActor, nullptr);
    world->Tick(0.016f);
    EXPECT_EQ(ticking->tickCount, 2u);
    EXPECT_EQ(ticking->postTickCount, 2u);
}

TEST_F(ComponentTest, ActorFlatStorageConstAccessAndWorldSimulationState)
{
    std::unique_ptr<World> world(World::CreateWorld());
    EXPECT_FALSE(world->IsSimulating());
    world->StartSimulation();
    EXPECT_TRUE(world->IsSimulating());
    world->StopSimulation();
    EXPECT_FALSE(world->IsSimulating());
    world->StartSimulation();
    EXPECT_TRUE(world->IsSimulating());
    world->Reset();
    EXPECT_FALSE(world->IsSimulating());

    auto *actor = world->CreateActor();
    actor->AddComponent<TestComponent>();
    actor->AddComponent<SingleSourceComponent>();

    const Actor &constActor = *actor;
    EXPECT_TRUE(constActor.HasComponent<TransformComponent>());
    EXPECT_TRUE(constActor.HasComponent<TestComponent>());
    EXPECT_TRUE(constActor.HasComponent<SingleSourceComponent>());
    EXPECT_FALSE(constActor.HasComponent<LifecycleComponent>());
    EXPECT_NE(constActor.GetComponent<SingleSourceComponent>(), nullptr);
    EXPECT_EQ(constActor.GetComponent<LifecycleComponent>(), nullptr);

    const auto &components = constActor.GetComponents();
    ASSERT_EQ(components.size(), 3u);
    EXPECT_TRUE(components[0].first < components[1].first);
    EXPECT_TRUE(components[1].first < components[2].first);
}

TEST_F(ComponentTest, WorldStreamingClonesViaPersistentDataWithoutJsonRoundTrip)
{
    std::unique_ptr<World> world(World::CreateWorld());
    auto                   defActor = std::make_unique<Actor>(Uuid::Create());
    defActor->SetName("Streamed");
    defActor->AddComponent<TransformComponent>();
    auto *srcComp = defActor->AddComponent<SingleSourceComponent>();
    ASSERT_NE(srcComp, nullptr);

    const Uuid            meshId = Uuid::Create();
    SingleSourceAssetData data{meshId, 7, "streamed"};
    std::string           error;
    ASSERT_TRUE(srcComp->ApplyPersistentData(&data, error));
    const Uuid actorId = defActor->GetUuid();

    std::vector<std::unique_ptr<Actor>> defs;
    defs.push_back(std::move(defActor));

    const Uuid cellId = Uuid::Create();
    ASSERT_TRUE(world->GetStreaming().AddCell(cellId, defs, error, WorldCellTarget::Active)) << error;
    world->Tick(0.016f);

    EXPECT_EQ(world->GetStreaming().GetState(cellId), WorldCellState::Active);
    auto *liveActor = world->GetActorByUuid(actorId);
    ASSERT_NE(liveActor, nullptr);
    auto *liveComp = liveActor->GetComponent<SingleSourceComponent>();
    ASSERT_NE(liveComp, nullptr);
    EXPECT_EQ(liveComp->GetData().mesh, meshId);
    EXPECT_EQ(liveComp->GetData().count, 7);
    EXPECT_EQ(liveComp->GetData().tag, "streamed");
    EXPECT_EQ(liveComp->loadJsonCount, 0u);
    EXPECT_EQ(srcComp->saveJsonCount, 0u);
}

TEST_F(ComponentTest, SetPersistentFieldAndEditDataValidateAndNotify)
{
    std::unique_ptr<World> world(World::CreateWorld());
    auto                  *actor = world->CreateActor();
    auto                  *comp  = actor->AddComponent<SingleSourceComponent>();
    ASSERT_NE(comp, nullptr);

    std::string error;
    EXPECT_FALSE(comp->SetPersistentField("count", Any(-1), &error));
    EXPECT_EQ(error, "count must be non-negative");
    EXPECT_EQ(comp->GetData().count, 0);
    EXPECT_EQ(comp->changeCount, 0u);

    EXPECT_FALSE(comp->SetPersistentField("count", Any(std::string("wrongType")), &error));
    EXPECT_FALSE(comp->SetPersistentField("nonexistent", Any(1), &error));

    EXPECT_TRUE(comp->SetPersistentField("count", Any(int32_t{9}), &error));
    EXPECT_EQ(comp->GetData().count, 9);
    EXPECT_EQ(comp->changeCount, 1u);
    EXPECT_EQ(comp->lastChangedField, "count");

    EXPECT_FALSE(comp->EditData([](SingleSourceAssetData &d) { d.count = -2; }, "count", &error));
    EXPECT_EQ(comp->GetData().count, 9);
    EXPECT_EQ(comp->changeCount, 1u);

    EXPECT_TRUE(comp->EditData([](SingleSourceAssetData &d) {
        d.count = 15;
        d.tag   = "edited";
    }, "tag", &error));
    EXPECT_EQ(comp->GetData().count, 15);
    EXPECT_EQ(comp->GetData().tag, "edited");
    EXPECT_EQ(comp->changeCount, 2u);
    EXPECT_EQ(comp->lastChangedField, "tag");
}
