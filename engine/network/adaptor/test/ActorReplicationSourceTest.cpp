//
// Created on 2026/10/03.
//

#include <network/LoopbackTransport.h>
#include <network/replication/ReplicationHost.h>
#include <network/replication/ReplicationSnapshot.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkWorldHost.h>
#include <network/world/NetworkWorldSession.h>
#include <network/world/NetworkWorldSubSystem.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include <gtest/gtest.h>

#include <limits>
#include <memory>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::net;

namespace {

    struct ReplData {
        float x      = 0.f;
        float y      = 0.f;
        float secret = 0.f;
        float hidden = 0.f;
    };

    class ReplComponent : public ComponentAdaptor<ReplData> {
    public:
        COMPONENT_RUNTIME_INFO(ReplComponent)

        static int  SetterCalls;
        static bool LastApplyGuard;

        static void Reflect(SerializationContext *context)
        {
            context->Register<ReplData>("ReplTestData")
                .Member<&ReplData::x>("x")
                .Member<&ReplData::y>("y")
                .Member<&ReplData::secret>("secret")
                .Member<&ReplData::hidden>("hidden");

            REGISTER_BEGIN(ReplComponent, context)
                REGISTER_MEMBER(X, SetX, GetX)
                    SET_REPLICATED()
                REGISTER_MEMBER(Y, SetY, GetY)
                    SET_REPLICATED()
                REGISTER_MEMBER(Secret, SetSecret, GetSecret)
                    SET_REPLICATED()
                    .Property(static_cast<uint32_t>(CommonPropertyKey::REPLICATION_CONDITION),
                              Any(static_cast<uint32_t>(ReplicationCondition::OwnerOnly)))
                REGISTER_MEMBER(Hidden, SetHidden, GetHidden);
        }

        void SetX(float v)
        {
            data.x = v;
            ++SetterCalls;
            LastApplyGuard = IsApplyingReplication();
        }
        float GetX() const { return data.x; }

        void  SetY(float v) { data.y = v; }
        float GetY() const { return data.y; }

        void  SetSecret(float v) { data.secret = v; }
        float GetSecret() const { return data.secret; }

        void  SetHidden(float v) { data.hidden = v; }
        float GetHidden() const { return data.hidden; }
    };

    int  ReplComponent::SetterCalls    = 0;
    bool ReplComponent::LastApplyGuard = false;

    constexpr ReplicationTypeId REPL_TYPE = 77;

    class ReplicaRemovalGuard final : public ComponentBase {
    public:
        COMPONENT_RUNTIME_INFO(ReplicaRemovalGuard)

        bool CanRemoveSibling(const Uuid &type, std::string &error) const override
        {
            if (type == TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId) {
                error = "Replica is required by a sibling";
                return false;
            }
            return true;
        }
    };

    class ReflectionEnvironment final : public testing::Environment {
    public:
        void SetUp() override
        {
            ReplComponent::Reflect(SerializationContext::Get());
            ComponentFactory::Get()->RegisterComponent<ReplComponent>("NetworkWorldTest");
            SerializationContext::Get()->Register<ReplicaRemovalGuard>("ReplicaRemovalGuard");
            RegisterNetworkWorldMeta(SerializationContext::Get());
        }
    };

    const auto *reflectionEnvironment = testing::AddGlobalTestEnvironment(new ReflectionEnvironment);

} // namespace

TEST(ActorReplicationSourceTest, RejectedRemovalReturnsFailureAndPreservesReplica)
{
    std::unique_ptr<World> world(World::CreateWorld());
    auto                  *actor     = world->CreateActor(Uuid::Create());
    auto                  *component = actor->AddComponent<ReplComponent>();
    ASSERT_TRUE(component);
    ASSERT_TRUE(actor->AddComponent<ReplicaRemovalGuard>());
    ActorReplicationSource source(*world);
    source.RegisterComponent(component->GetTypeId(), REPL_TYPE);
    const auto entity = ActorReplicationSource::EntityIdFor(actor->GetUuid());

    EXPECT_FALSE(source.DestroyReplica(entity, REPL_TYPE));
    EXPECT_EQ(actor->GetComponent<ReplComponent>(), component);
    EXPECT_TRUE(source.FindReplica(entity, REPL_TYPE));
    EXPECT_EQ(actor->GetLastError(), "Replica is required by a sibling");
    ASSERT_TRUE(actor->RemoveComponent<ReplicaRemovalGuard>());
    EXPECT_TRUE(source.DestroyReplica(entity, REPL_TYPE));
    EXPECT_FALSE(source.FindReplica(entity, REPL_TYPE));
    EXPECT_TRUE(source.DestroyReplica(entity, REPL_TYPE));
}

TEST(ActorReplicationSourceTest, EncodeApplyReplicatedFields)
{
    std::unique_ptr<World> server(World::CreateWorld());
    std::unique_ptr<World> client(World::CreateWorld());

    const Uuid id          = Uuid::CreateWithSeed(4242);
    auto      *serverActor = server->CreateActor(id);
    auto      *serverComp  = serverActor->AddComponent<ReplComponent>();
    ASSERT_NE(serverComp, nullptr);
    serverComp->SetX(1.5f);
    serverComp->SetY(2.5f);
    serverComp->SetHidden(9.f);

    const Uuid typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;

    ActorReplicationSource serverSource(*server);
    serverSource.RegisterComponent(typeId, REPL_TYPE);

    std::vector<uint8_t> payload;
    ReplicatedEntityId   entity = 0;
    ReplicationTypeId    rtype  = 0;
    uint32_t             fields = 0;
    serverSource.ForEachRecord([&](IReplicationRecord &record) {
        payload.clear();
        record.Encode(payload);
        entity = record.Entity();
        rtype  = record.Type();
        fields = record.FieldCount();
    });

    EXPECT_EQ(fields, 3u); // X, Y, Secret replicated; Hidden not
    EXPECT_EQ(rtype, REPL_TYPE);
    EXPECT_GT(payload.size(), 0u);

    auto                  *clientActor = client->CreateActor(id);
    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    auto *record = clientSource.CreateReplica(entity, rtype);
    ASSERT_NE(record, nullptr);

    ReplComponent::SetterCalls    = 0;
    ReplComponent::LastApplyGuard = false;
    record->Apply(payload);

    auto *clientComp = clientActor->GetComponent<ReplComponent>();
    ASSERT_NE(clientComp, nullptr);
    EXPECT_FLOAT_EQ(clientComp->GetX(), 1.5f);
    EXPECT_FLOAT_EQ(clientComp->GetY(), 2.5f);
    EXPECT_FLOAT_EQ(clientComp->GetHidden(), 0.f);
    EXPECT_EQ(ReplComponent::SetterCalls, 1);
    EXPECT_TRUE(ReplComponent::LastApplyGuard);
}

TEST(ActorReplicationSourceTest, SnapshotLoopback)
{
    std::unique_ptr<World> server(World::CreateWorld());
    std::unique_ptr<World> client(World::CreateWorld());

    const Uuid id    = Uuid::CreateWithSeed(777);
    auto      *sComp = server->CreateActor(id)->AddComponent<ReplComponent>();
    ASSERT_NE(sComp, nullptr);
    sComp->SetX(3.f);
    sComp->SetY(4.f);
    sComp->SetHidden(5.f);

    const Uuid typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;

    ActorReplicationSource serverSource(*server);
    serverSource.RegisterComponent(typeId, REPL_TYPE);

    ReplicationConfig              config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t>           message;
    SnapshotCodec::BuildState(serverSource, state, config, 1, message);
    ASSERT_GT(message.size(), 0u);

    client->CreateActor(id);
    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(clientSource, message, sequence));

    auto *cComp = client->GetActorByUuid(id)->GetComponent<ReplComponent>();
    ASSERT_NE(cComp, nullptr);
    EXPECT_FLOAT_EQ(cComp->GetX(), 3.f);
    EXPECT_FLOAT_EQ(cComp->GetY(), 4.f);
    EXPECT_FLOAT_EQ(cComp->GetHidden(), 0.f);
}

TEST(ActorReplicationSourceTest, IterationOrderIsDeterministic)
{
    std::unique_ptr<World> world(World::CreateWorld());

    const Uuid idA = Uuid::CreateWithSeed(11);
    const Uuid idB = Uuid::CreateWithSeed(22);
    const Uuid idC = Uuid::CreateWithSeed(33);
    world->CreateActor(idC)->AddComponent<ReplComponent>();
    world->CreateActor(idA)->AddComponent<ReplComponent>();
    world->CreateActor(idB)->AddComponent<ReplComponent>();

    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource source(*world);
    source.RegisterComponent(typeId, REPL_TYPE);

    std::vector<ReplicatedEntityId> first;
    source.ForEachRecord([&](IReplicationRecord &r) { first.push_back(r.Entity()); });

    std::vector<ReplicatedEntityId> second;
    source.ForEachRecord([&](IReplicationRecord &r) { second.push_back(r.Entity()); });
    EXPECT_EQ(first, second);

    ASSERT_EQ(first.size(), 3u);
    world->GetActorByUuid(idA)->RemoveComponent<ReplComponent>();

    std::vector<ReplicatedEntityId> expected;
    for (auto entity : first) {
        if (entity != ActorReplicationSource::EntityIdFor(idA)) {
            expected.push_back(entity);
        }
    }

    std::vector<ReplicatedEntityId> after;
    source.ForEachRecord([&](IReplicationRecord &r) { after.push_back(r.Entity()); });
    EXPECT_EQ(after, expected);
}

TEST(ActorReplicationSourceTest, IndexTracksAttachDetach)
{
    std::unique_ptr<World> world(World::CreateWorld());
    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;

    ActorReplicationSource source(*world);
    source.RegisterComponent(typeId, REPL_TYPE);

    const Uuid id    = Uuid::CreateWithSeed(555);
    auto      *actor = world->CreateActor(id);
    actor->AddComponent<ReplComponent>();

    const auto entity = ActorReplicationSource::EntityIdFor(id);
    ASSERT_NE(source.CreateReplica(entity, REPL_TYPE), nullptr);

    auto owned = world->DetachFromWorld(actor);
    EXPECT_EQ(source.FindReplica(entity, REPL_TYPE), nullptr);

    world->AttachToWorld(std::move(owned));
    EXPECT_NE(source.FindReplica(entity, REPL_TYPE), nullptr);
}

TEST(ActorReplicationSourceTest, FieldEncodeApply)
{
    std::unique_ptr<World> world(World::CreateWorld());
    const Uuid             id    = Uuid::CreateWithSeed(99);
    auto                  *actor = world->CreateActor(id);
    auto                  *comp  = actor->AddComponent<ReplComponent>();
    comp->SetX(1.f);
    comp->SetY(2.f);

    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource source(*world);
    source.RegisterComponent(typeId, REPL_TYPE);

    IReplicationRecord *record = nullptr;
    source.ForEachRecord([&](IReplicationRecord &r) { record = &r; });
    ASSERT_NE(record, nullptr);

    std::vector<uint8_t> fieldX;
    record->EncodeField(0, fieldX);
    comp->SetX(0.f);
    record->ApplyField(0, fieldX);
    EXPECT_FLOAT_EQ(comp->GetX(), 1.f);
    EXPECT_FLOAT_EQ(comp->GetY(), 2.f);

    std::vector<uint8_t> fieldY;
    record->EncodeField(1, fieldY);
    comp->SetY(0.f);
    record->ApplyField(1, fieldY);
    EXPECT_FLOAT_EQ(comp->GetY(), 2.f);
}

TEST(ActorReplicationSourceTest, DormantTickEmitsNoEmptySnapshotAndKeepsSequenceContiguous)
{
    std::unique_ptr<World> server(World::CreateWorld());
    std::unique_ptr<World> client(World::CreateWorld());

    const Uuid idA   = Uuid::CreateWithSeed(101);
    const Uuid idB   = Uuid::CreateWithSeed(202);
    auto      *compA = server->CreateActor(idA)->AddComponent<ReplComponent>();
    auto      *compB = server->CreateActor(idB)->AddComponent<ReplComponent>();
    ASSERT_NE(compA, nullptr);
    ASSERT_NE(compB, nullptr);
    compA->SetX(1.f);
    compB->SetX(2.f);

    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource serverSource(*server);
    serverSource.RegisterComponent(typeId, REPL_TYPE);

    client->CreateActor(idA);
    client->CreateActor(idB);
    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    ReplicationConfig                 config;
    SnapshotCodec::ConnectionState    state;
    EncodedRecordCache                cache;
    std::vector<std::vector<uint8_t>> messages;

    SnapshotCodec::BuildStateMessages(serverSource, state, config, 1, ConnectionId{1, 1}, messages, &cache);
    ASSERT_EQ(messages.size(), 1u);
    SnapshotSequence applied = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(clientSource, messages[0], applied));
    EXPECT_EQ(applied, 1u);
    SnapshotCodec::Acknowledge(state, applied);

    SnapshotCodec::BuildStateMessages(serverSource, state, config, state.lastSent + 1, ConnectionId{1, 1}, messages,
                                      &cache);
    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(state.lastSent, 1u);

    compA->SetX(7.f);
    SnapshotCodec::BuildStateMessages(serverSource, state, config, state.lastSent + 1, ConnectionId{1, 1}, messages,
                                      &cache);
    ASSERT_EQ(messages.size(), 1u);
    bool full = true;
    ASSERT_TRUE(SnapshotCodec::ParseState(messages[0], applied, full));
    EXPECT_EQ(applied, 2u);
    EXPECT_FALSE(full);
    ASSERT_TRUE(SnapshotCodec::ApplyState(clientSource, messages[0], applied));
    EXPECT_FLOAT_EQ(client->GetActorByUuid(idA)->GetComponent<ReplComponent>()->GetX(), 7.f);
    EXPECT_FLOAT_EQ(client->GetActorByUuid(idB)->GetComponent<ReplComponent>()->GetX(), 2.f);
}

TEST(ActorReplicationSourceTest, RevisionTrackingAndSpatialPositionSync)
{
    std::unique_ptr<World> world(World::CreateWorld());
    const Uuid             id    = Uuid::CreateWithSeed(808);
    auto                  *actor = world->CreateActor(id);
    actor->AddComponent<ReplComponent>()->SetX(4.f);
    actor->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3{50.0f, 0.0f, 0.0f});

    UniformGridInterestIndex grid(16.0f);
    ActorReplicationSource   source(*world);
    source.EnableRevisionTracking(true);
    source.SetSpatialIndex(&grid);
    source.RegisterComponent(TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId, REPL_TYPE);
    source.SyncSpatialPositions();

    const uint32_t rev1 = source.GetRevision(id);
    EXPECT_GE(rev1, 1u);
    source.MarkDirty(id);
    EXPECT_EQ(source.GetRevision(id), rev1 + 1u);

    std::unordered_set<ReplicatedEntityId> prev;
    std::unordered_set<ReplicatedEntityId> visible;
    grid.Query(ViewerInterest{{0.0f, 0.0f, 0.0f}, 30.0f, 40.0f}, prev, visible);
    EXPECT_TRUE(visible.empty());

    grid.Query(ViewerInterest{{45.0f, 0.0f, 0.0f}, 10.0f, 15.0f}, prev, visible);
    EXPECT_EQ(visible.count(ActorReplicationSource::EntityIdFor(id)), 1u);
}

TEST(NetworkWorldHostTest, ActorSpawnDespawnBufferedUntilPostTickApply)
{
    LoopbackHub       hub;
    LoopbackTransport serverBackend(hub);
    LoopbackTransport clientBackend(hub);
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig sCfg;
    sCfg.role = NetworkRole::Server;
    NetworkHost serverHost(sCfg);
    serverHost.SetServer(true);
    serverHost.AttachTransport(NetworkRole::Server, &serverBackend);
    ASSERT_TRUE(serverHost.Listen(NetworkAddress::Parse("loopback:9610")));

    NetworkHostConfig cCfg;
    cCfg.role = NetworkRole::Client;
    NetworkHost clientHost(cCfg);
    clientHost.AttachTransport(NetworkRole::Client, &clientBackend);

    std::unique_ptr<World> serverWorld(World::CreateWorld());
    std::unique_ptr<World> clientWorld(World::CreateWorld());

    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource serverSource(*serverWorld);
    serverSource.RegisterComponent(typeId, REPL_TYPE);
    ActorReplicationSource clientSource(*clientWorld);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    ReplicationHost serverRepl(serverHost, serverSource);
    serverRepl.SetServer(true);
    ReplicationHost clientRepl(clientHost, clientSource);

    NetworkWorldHost serverWorldHost(serverHost, *serverWorld);
    serverWorldHost.SetServer(true);
    NetworkWorldHost clientWorldHost(clientHost, *clientWorld);

    clientHost.Connect(NetworkAddress::Parse("loopback:9610"));
    for (int i = 0; i < 10; ++i) {
        clientHost.Update();
        serverHost.Update();
    }

    const Uuid actorId = Uuid::CreateWithSeed(9001);
    auto      *sActor  = serverWorld->CreateActor(actorId);
    sActor->AddComponent<ReplComponent>()->SetX(12.5f);
    serverWorldHost.BroadcastActorSpawn(actorId, 42u, SessionId{7});

    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    EXPECT_EQ(clientWorld->GetActorByUuid(actorId), nullptr);
    EXPECT_EQ(clientWorldHost.PendingOpCount(), 1u);

    EXPECT_EQ(clientWorldHost.PostTickApply(), 1u);
    ASSERT_NE(clientWorld->GetActorByUuid(actorId), nullptr);

    serverRepl.Update(1.0 / 30.0);
    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    auto *cComp = clientWorld->GetActorByUuid(actorId)->GetComponent<ReplComponent>();
    ASSERT_NE(cComp, nullptr);
    EXPECT_FLOAT_EQ(cComp->GetX(), 12.5f);

    serverWorldHost.BroadcastActorDespawn(actorId);
    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    EXPECT_NE(clientWorld->GetActorByUuid(actorId), nullptr);
    EXPECT_EQ(clientWorldHost.PostTickApply(), 1u);
    EXPECT_EQ(clientWorld->GetActorByUuid(actorId), nullptr);
}

TEST(NetworkWorldSubSystemTest, RegistersValidatesAndActivatesOnlyDuringSimulation)
{
    ASSERT_TRUE(RegisterNetworkWorldSubSystem());
    const auto *reg = WorldSubSystemRegistry::Get().GetRegistration(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()));
    ASSERT_NE(reg, nullptr);

    NetworkWorldConfig badCfg;
    badCfg.tickRateHz = 0;
    std::string error;
    EXPECT_FALSE(reg->validate(Any(badCfg), error));
    EXPECT_FALSE(error.empty());

    NetworkWorldConfig nanCfg;
    nanCfg.aoiCellSize = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(reg->validate(Any(nanCfg), error));

    NetworkWorldConfig okCfg;
    okCfg.server        = true;
    okCfg.tickRateHz    = 30;
    okCfg.transportName = "loopback";
    okCfg.bindAddress   = "loopback:9620";
    error.clear();
    EXPECT_TRUE(reg->validate(Any(okCfg), error));

    std::unique_ptr<World> world(World::CreateWorld());
    auto sub = WorldSubSystemRegistry::Get().Create(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()), *world, Any(okCfg));
    ASSERT_NE(sub, nullptr);
    auto *rawSub = static_cast<NetworkWorldSubSystem *>(sub.get());
    world->AddSubSystem(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()), sub.release());

    // Edit mode: no transport/session active before StartSimulation().
    EXPECT_EQ(rawSub->GetHost(), nullptr);

    // Simulation mode: session starts, PreTick/Tick run automatically, Reset stays safe, StopSimulation tears down.
    world->StartSimulation();
    EXPECT_NE(rawSub->GetHost(), nullptr);
    EXPECT_NE(rawSub->GetSource(), nullptr);
    EXPECT_NE(rawSub->GetReplicationHost(), nullptr);
    EXPECT_NE(rawSub->GetWorldHost(), nullptr);
    EXPECT_NE(rawSub->GetRpcHost(), nullptr);

    world->CreateActor(Uuid::CreateWithSeed(12345));
    world->Tick(1.0f / 30.0f);
    EXPECT_EQ(rawSub->GetWorldHost()->PostTickApply(), 0u);

    // World::Reset() must clear tracked actor pointers safely without UAF on subsequent Tick.
    world->Reset();
    world->Tick(1.0f / 30.0f);

    world->StopSimulation();
    EXPECT_EQ(rawSub->GetHost(), nullptr);

    world.reset();
    UnregisterNetworkWorldSubSystem();
}

TEST(ActorReplicationSourceTest, QuantizedFieldSpecShrinksWirePayloadAndRoundTrips)
{
    std::unique_ptr<World> server(World::CreateWorld());
    std::unique_ptr<World> client(World::CreateWorld());

    const Uuid id    = Uuid::CreateWithSeed(909);
    auto      *sComp = server->CreateActor(id)->AddComponent<ReplComponent>();
    ASSERT_NE(sComp, nullptr);
    sComp->SetX(12.75f);
    sComp->SetY(-3.5f);
    client->CreateActor(id)->AddComponent<ReplComponent>();

    const Uuid             typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource rawSource(*server);
    rawSource.RegisterComponent(typeId, REPL_TYPE);
    std::vector<uint8_t> rawBytes;
    rawSource.FindReplica(ActorReplicationSource::EntityIdFor(id), REPL_TYPE)->Encode(rawBytes);

    ActorReplicationSource serverSource(*server);
    serverSource.RegisterComponent(typeId, REPL_TYPE);
    ASSERT_TRUE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, -100.0f, 100.0f}));
    ASSERT_TRUE(serverSource.SetFieldQuantization(REPL_TYPE, {"Y", FieldQuantizeKind::HalfFloat16, 0.0f, 0.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"NoSuchField", FieldQuantizeKind::HalfFloat16, 0.0f, 0.0f}));

    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);
    ASSERT_TRUE(clientSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, -100.0f, 100.0f}));
    ASSERT_TRUE(clientSource.SetFieldQuantization(REPL_TYPE, {"Y", FieldQuantizeKind::HalfFloat16, 0.0f, 0.0f}));

    std::vector<uint8_t> quantBytes;
    serverSource.FindReplica(ActorReplicationSource::EntityIdFor(id), REPL_TYPE)->Encode(quantBytes);
    EXPECT_LT(quantBytes.size(), rawBytes.size());

    clientSource.FindReplica(ActorReplicationSource::EntityIdFor(id), REPL_TYPE)->Apply(quantBytes);
    auto *cComp = client->GetActorByUuid(id)->GetComponent<ReplComponent>();
    ASSERT_NE(cComp, nullptr);
    EXPECT_NEAR(cComp->GetX(), 12.75f, 0.01f);
    EXPECT_NEAR(cComp->GetY(), -3.5f, 0.01f);

    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedVec3_16, -10.0f, 10.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::QuatSmallestThree48, 0.0f, 0.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, 10.0f, 10.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, 20.0f, 10.0f}));
}

TEST(NetworkWorldSessionTest, PieSingleProcessServerAndTwoClientsReplicateTransformDynamicAndOwnerOnly)
{
    LoopbackHub hub;

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliAWorld(World::CreateWorld());
    std::unique_ptr<World> cliBWorld(World::CreateWorld());

    NetworkWorldSessionConfig srvCfg;
    srvCfg.server              = true;
    srvCfg.transportName       = "loopback";
    srvCfg.transportConfig.hub = &hub;
    srvCfg.bindAddress         = "loopback:42100";
    NetworkWorldSession srvSession;
    ASSERT_TRUE(srvSession.Start(*srvWorld, srvCfg, nullptr, true));

    NetworkWorldSessionConfig cliCfg;
    cliCfg.server              = false;
    cliCfg.transportName       = "loopback";
    cliCfg.transportConfig.hub = &hub;
    cliCfg.connectAddress      = "loopback:42100";
    NetworkWorldSession cliASession;
    NetworkWorldSession cliBSession;
    ASSERT_TRUE(cliASession.Start(*cliAWorld, cliCfg, nullptr, false));
    ASSERT_TRUE(cliBSession.Start(*cliBWorld, cliCfg, nullptr, false));

    const Uuid replTypeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    srvSession.GetSource()->RegisterComponent(replTypeId, REPL_TYPE);
    cliASession.GetSource()->RegisterComponent(replTypeId, REPL_TYPE);
    cliBSession.GetSource()->RegisterComponent(replTypeId, REPL_TYPE);

    std::vector<std::string> onRepFieldsA;
    bool                     sawApplyingGuard = false;
    cliASession.GetSource()->SetOnRepCallback([&](ReplicatedEntityId, const Uuid &, std::string_view fieldName) {
        onRepFieldsA.emplace_back(fieldName);
        if (IsApplyingReplication()) {
            sawApplyingGuard = true;
        }
    });

    auto pumpAll = [&](int steps) {
        for (int i = 0; i < steps; ++i) {
            srvSession.PreWorldTick();
            cliASession.PreWorldTick();
            cliBSession.PreWorldTick();
            srvSession.PostWorldTick(1.0 / 30.0, true);
            cliASession.PostWorldTick(1.0 / 30.0, true);
            cliBSession.PostWorldTick(1.0 / 30.0, true);
        }
    };
    pumpAll(6);

    const SessionId sessionA = cliASession.GetWorldHost()->GetLocalSession();
    const SessionId sessionB = cliBSession.GetWorldHost()->GetLocalSession();
    ASSERT_TRUE(IsValid(sessionA));
    ASSERT_TRUE(IsValid(sessionB));
    ASSERT_NE(sessionA, sessionB);

    // Spawn an actor owned by Client A with TransformComponent, ReplComponent (including OwnerOnly Secret),
    // and DynamicReplicatedComponent (WITHOUT pre-declaring slots on clients!).
    const Uuid heroUuid = Uuid::CreateWithSeed(1001);
    Actor     *srvHero  = srvWorld->CreateActor(heroUuid);
    srvHero->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3{10.0f, 20.0f, 30.0f});
    auto *srvRepl = srvHero->AddComponent<ReplComponent>();
    srvRepl->SetX(42.0f);
    srvRepl->SetY(7.0f);
    srvRepl->SetSecret(999.0f);
    auto *srvDyn = srvHero->AddComponent<DynamicReplicatedComponent>();
    const uint32_t hpSlot   = srvDyn->DeclareSlot("hp", DynamicFieldType::Float);
    const uint32_t nameSlot = srvDyn->DeclareSlot("name", DynamicFieldType::String);
    ASSERT_TRUE(srvDyn->SetFloat(hpSlot, 85.5f));
    ASSERT_TRUE(srvDyn->SetString(nameSlot, "Hero"));

    srvSession.GetWorldHost()->BroadcastActorSpawn(heroUuid, 77u, sessionA);
    pumpAll(6);

    Actor *heroA = cliAWorld->GetActorByUuid(heroUuid);
    Actor *heroB = cliBWorld->GetActorByUuid(heroUuid);
    ASSERT_NE(heroA, nullptr);
    ASSERT_NE(heroB, nullptr);

    // 1) Builtin TransformComponent auto-replicated to both clients!
    EXPECT_FLOAT_EQ(heroA->GetComponent<TransformComponent>()->GetLocalTranslation().x, 10.0f);
    EXPECT_FLOAT_EQ(heroA->GetComponent<TransformComponent>()->GetLocalTranslation().z, 30.0f);
    EXPECT_FLOAT_EQ(heroB->GetComponent<TransformComponent>()->GetLocalTranslation().y, 20.0f);

    // 2) NetIdentityComponent authority roles assigned correctly.
    EXPECT_EQ(heroA->GetComponent<NetIdentityComponent>()->GetNetRole(), NetAuthorityRole::AutonomousProxy);
    EXPECT_EQ(heroB->GetComponent<NetIdentityComponent>()->GetNetRole(), NetAuthorityRole::SimulatedProxy);

    // 3) ReplicationCondition::OwnerOnly: Client A received Secret==999, Client B did NOT!
    ASSERT_NE(heroA->GetComponent<ReplComponent>(), nullptr);
    ASSERT_NE(heroB->GetComponent<ReplComponent>(), nullptr);
    EXPECT_FLOAT_EQ(heroA->GetComponent<ReplComponent>()->GetX(), 42.0f);
    EXPECT_FLOAT_EQ(heroA->GetComponent<ReplComponent>()->GetSecret(), 999.0f);
    EXPECT_FLOAT_EQ(heroB->GetComponent<ReplComponent>()->GetX(), 42.0f);
    EXPECT_FLOAT_EQ(heroB->GetComponent<ReplComponent>()->GetSecret(), 0.0f);

    // 4) DynamicReplicatedComponent self-describing v2 wire format auto-created slots on clients!
    auto *dynA = heroA->GetComponent<DynamicReplicatedComponent>();
    auto *dynB = heroB->GetComponent<DynamicReplicatedComponent>();
    ASSERT_NE(dynA, nullptr);
    ASSERT_NE(dynB, nullptr);
    float       hpA = 0.0f;
    std::string nameB;
    ASSERT_TRUE(dynA->GetFloat(dynA->FindSlot("hp"), hpA));
    ASSERT_TRUE(dynB->GetString(dynB->FindSlot("name"), nameB));
    EXPECT_FLOAT_EQ(hpA, 85.5f);
    EXPECT_EQ(nameB, "Hero");

    EXPECT_TRUE(sawApplyingGuard);
    EXPECT_FALSE(onRepFieldsA.empty());
}

TEST(NetworkWorldSessionTest, GameplayRpcEnforcesOwnershipAndRoutesServerClientMulticast)
{
    LoopbackHub       hub;
    LoopbackTransport srvBackend(hub);
    LoopbackTransport cliABackend(hub);
    LoopbackTransport cliBBackend(hub);
    ASSERT_TRUE(srvBackend.Init());
    ASSERT_TRUE(cliABackend.Init());
    ASSERT_TRUE(cliBBackend.Init());

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliAWorld(World::CreateWorld());
    std::unique_ptr<World> cliBWorld(World::CreateWorld());

    NetworkWorldSession srvSession;
    NetworkWorldSession cliASession;
    NetworkWorldSession cliBSession;

    NetworkWorldSessionConfig srvCfg;
    srvCfg.server      = true;
    srvCfg.bindAddress = "127.0.0.1:42102";
    ASSERT_TRUE(srvSession.Start(*srvWorld, srvCfg, &srvBackend, true));

    NetworkWorldSessionConfig cliCfg;
    cliCfg.server         = false;
    cliCfg.connectAddress = "127.0.0.1:42102";
    ASSERT_TRUE(cliASession.Start(*cliAWorld, cliCfg, &cliABackend, false));
    ASSERT_TRUE(cliBSession.Start(*cliBWorld, cliCfg, &cliBBackend, false));

    auto pumpAll = [&]() {
        for (int i = 0; i < 4; ++i) {
            srvSession.PreWorldTick();
            cliASession.PreWorldTick();
            cliBSession.PreWorldTick();
        }
    };
    pumpAll();

    const SessionId sessionA = cliASession.GetWorldHost()->GetLocalSession();
    const SessionId sessionB = cliBSession.GetWorldHost()->GetLocalSession();
    ASSERT_TRUE(IsValid(sessionA));
    ASSERT_TRUE(IsValid(sessionB));
    ASSERT_NE(sessionA, sessionB);

    const Uuid actorUuid = Uuid::CreateWithSeed(2001);
    Actor     *srvActor  = srvWorld->CreateActor(actorUuid);
    auto      *srvIdent  = srvActor->AddComponent<NetIdentityComponent>();
    srvIdent->SetOwnerSession(sessionA);
    srvIdent->SetNetRole(NetAuthorityRole::Authority);
    const ReplicatedEntityId entityId = ActorReplicationSource::EntityIdFor(actorUuid);

    uint32_t srvFireCalls   = 0;
    uint32_t cliADmgCalls   = 0;
    uint32_t cliBDmgCalls   = 0;
    uint32_t cliAVfxCalls   = 0;
    uint32_t cliBVfxCalls   = 0;
    uint8_t  lastServerByte = 0;

    srvSession.GetRpcHost()->RegisterHandler("Weapon.Fire", RpcKind::Server, true,
                                             [&](const RpcContext &ctx, std::span<const uint8_t> body) {
                                                 ++srvFireCalls;
                                                 EXPECT_EQ(ctx.senderSession, sessionA);
                                                 if (!body.empty()) {
                                                     lastServerByte = body[0];
                                                 }
                                             });
    cliASession.GetRpcHost()->RegisterHandler("Hud.Damage", RpcKind::Client, false,
                                              [&](const RpcContext &, std::span<const uint8_t>) { ++cliADmgCalls; });
    cliBSession.GetRpcHost()->RegisterHandler("Hud.Damage", RpcKind::Client, false,
                                              [&](const RpcContext &, std::span<const uint8_t>) { ++cliBDmgCalls; });
    cliASession.GetRpcHost()->RegisterHandler("Vfx.Burst", RpcKind::Multicast, false,
                                              [&](const RpcContext &, std::span<const uint8_t>) { ++cliAVfxCalls; });
    cliBSession.GetRpcHost()->RegisterHandler("Vfx.Burst", RpcKind::Multicast, false,
                                              [&](const RpcContext &, std::span<const uint8_t>) { ++cliBVfxCalls; });

    const std::vector<uint8_t> badPayload{0x11};
    ASSERT_EQ(cliBSession.GetRpcHost()->CallServerRpc(entityId, "Weapon.Fire", badPayload), NetResult::Ok);
    pumpAll();
    EXPECT_EQ(srvFireCalls, 0u);
    EXPECT_EQ(srvSession.GetRpcHost()->GetStats().rejected, 1u);

    const std::vector<uint8_t> goodPayload{0x5A};
    ASSERT_EQ(cliASession.GetRpcHost()->CallServerRpc(entityId, "Weapon.Fire", goodPayload), NetResult::Ok);
    pumpAll();
    EXPECT_EQ(srvFireCalls, 1u);
    EXPECT_EQ(lastServerByte, 0x5Au);

    ASSERT_EQ(srvSession.GetRpcHost()->CallOwnerClientRpc(entityId, NetworkRpcHost::RpcIdFor("Hud.Damage"), goodPayload),
              NetResult::Ok);
    EXPECT_EQ(srvSession.GetRpcHost()->CallMulticastRpc(entityId, NetworkRpcHost::RpcIdFor("Vfx.Burst"), goodPayload),
              2u);
    pumpAll();
    EXPECT_EQ(cliADmgCalls, 1u);
    EXPECT_EQ(cliBDmgCalls, 0u);
    EXPECT_EQ(cliAVfxCalls, 1u);
    EXPECT_EQ(cliBVfxCalls, 1u);
}

TEST(NetworkWorldSessionTest, LateJoinPacedSyncAutoAoIAndInterestedMulticastRpc)
{
    LoopbackHub       hub;
    LoopbackTransport srvBackend(hub);
    LoopbackTransport cliNearBackend(hub);
    LoopbackTransport cliFarBackend(hub);
    ASSERT_TRUE(srvBackend.Init());
    ASSERT_TRUE(cliNearBackend.Init());
    ASSERT_TRUE(cliFarBackend.Init());

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliNearWorld(World::CreateWorld());
    std::unique_ptr<World> cliFarWorld(World::CreateWorld());

    NetworkWorldSessionConfig srvCfg;
    srvCfg.server         = true;
    srvCfg.bindAddress    = "127.0.0.1:42105";
    srvCfg.aoiCellSize    = 20.0f;
    srvCfg.aoiEnterRadius = 30.0f;
    srvCfg.aoiExitRadius  = 40.0f;
    NetworkWorldSession srvSession;
    ASSERT_TRUE(srvSession.Start(*srvWorld, srvCfg, &srvBackend, true));

    // Spawn 100 pre-existing authoritative actors BEFORE clients join to test paced late-join sync!
    const Uuid worldBeaconId = Uuid::CreateWithSeed(4001);
    Actor     *beaconActor   = srvWorld->CreateActor(worldBeaconId);
    beaconActor->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3{0.0f, 0.0f, 0.0f});
    srvSession.GetWorldHost()->BroadcastActorSpawn(worldBeaconId, 77u);
    for (uint32_t i = 0; i < 99u; ++i) {
        const Uuid id = Uuid::CreateWithSeed(6000u + i);
        srvWorld->CreateActor(id);
        srvSession.GetWorldHost()->BroadcastActorSpawn(id, 1u);
    }

    NetworkWorldSessionConfig cliCfg;
    cliCfg.server         = false;
    cliCfg.connectAddress = "127.0.0.1:42105";
    NetworkWorldSession cliNearSession;
    NetworkWorldSession cliFarSession;
    ASSERT_TRUE(cliNearSession.Start(*cliNearWorld, cliCfg, &cliNearBackend, false));
    ASSERT_TRUE(cliFarSession.Start(*cliFarWorld, cliCfg, &cliFarBackend, false));

    auto pump = [&](int count) {
        for (int i = 0; i < count; ++i) {
            srvSession.PreWorldTick();
            cliNearSession.PreWorldTick();
            cliFarSession.PreWorldTick();
            srvWorld->Tick(1.0f / 30.0f);
            srvSession.PostWorldTick(1.0 / 30.0, true);
            cliNearSession.PostWorldTick(1.0 / 30.0, true);
            cliFarSession.PostWorldTick(1.0 / 30.0, true);
        }
    };
    pump(8);

    Actor *nearBeacon = cliNearWorld->GetActorByUuid(worldBeaconId);
    Actor *farBeacon  = cliFarWorld->GetActorByUuid(worldBeaconId);
    ASSERT_NE(nearBeacon, nullptr);
    ASSERT_NE(farBeacon, nullptr);
    EXPECT_EQ(cliNearWorld->GetActors().size(), 100u);
    EXPECT_EQ(cliFarWorld->GetActors().size(), 100u);
    ASSERT_NE(nearBeacon->GetComponent<NetIdentityComponent>(), nullptr);
    EXPECT_EQ(nearBeacon->GetComponent<NetIdentityComponent>()->GetArchetypeTag(), 77u);

    const SessionId nearSess = cliNearSession.GetWorldHost()->GetLocalSession();
    const SessionId farSess  = cliFarSession.GetWorldHost()->GetLocalSession();
    ASSERT_TRUE(IsValid(nearSess));
    ASSERT_TRUE(IsValid(farSess));

    auto *nearAvatar = srvWorld->CreateActor(Uuid::CreateWithSeed(4002));
    nearAvatar->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3{5.0f, 0.0f, 0.0f});
    nearAvatar->AddComponent<NetIdentityComponent>()->SetOwnerSession(nearSess);

    auto *farAvatar = srvWorld->CreateActor(Uuid::CreateWithSeed(4003));
    farAvatar->GetComponent<TransformComponent>()->SetLocalTranslation(Vector3{500.0f, 0.0f, 0.0f});
    farAvatar->AddComponent<NetIdentityComponent>()->SetOwnerSession(farSess);

    pump(4);

    uint32_t nearMulticastHits = 0;
    uint32_t farMulticastHits  = 0;
    cliNearSession.GetRpcHost()->RegisterHandler("Beacon.Pulse", RpcKind::Multicast, false,
                                                 [&](const RpcContext &, std::span<const uint8_t>) { ++nearMulticastHits; });
    cliFarSession.GetRpcHost()->RegisterHandler("Beacon.Pulse", RpcKind::Multicast, false,
                                                [&](const RpcContext &, std::span<const uint8_t>) { ++farMulticastHits; });

    const ReplicatedEntityId   beaconEntity = ActorReplicationSource::EntityIdFor(worldBeaconId);
    const std::vector<uint8_t> pulse{0x7F};
    const uint32_t             sent = srvSession.GetRpcHost()->CallMulticastRpcForInterested(
        beaconEntity, "Beacon.Pulse", pulse, *srvSession.GetReplicationHost());
    EXPECT_EQ(sent, 1u);
    pump(4);

    EXPECT_EQ(nearMulticastHits, 1u);
    EXPECT_EQ(farMulticastHits, 0u);
}

TEST(NetworkWorldSessionTest, CaptureAndRestoreActorStatePreservesReflectedAndDynamicComponents)
{
    std::unique_ptr<World> worldA(World::CreateWorld());
    std::unique_ptr<World> worldB(World::CreateWorld());

    const Uuid                  replTypeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    constexpr ReplicationTypeId DYN_TYPE   = 444;

    ActorReplicationSource sourceA(*worldA);
    sourceA.RegisterComponent(replTypeId, REPL_TYPE);
    sourceA.RegisterDynamicComponent(DYN_TYPE);

    ActorReplicationSource sourceB(*worldB);
    sourceB.RegisterComponent(replTypeId, REPL_TYPE);
    sourceB.RegisterDynamicComponent(DYN_TYPE);

    const Uuid actorId = Uuid::CreateWithSeed(5005);
    Actor     *actorA  = worldA->CreateActor(actorId);
    auto      *compA   = actorA->AddComponent<ReplComponent>();
    compA->SetX(13.5f);
    compA->SetY(-7.25f);
    auto          *dynA      = actorA->AddComponent<DynamicReplicatedComponent>();
    const uint32_t scoreSlot = dynA->DeclareSlot("score", DynamicFieldType::Int64);
    ASSERT_TRUE(dynA->SetInt64(scoreSlot, 9999));

    std::vector<uint8_t> blob;
    ASSERT_TRUE(sourceA.CaptureActorState(actorId, blob));
    ASSERT_FALSE(blob.empty());

    Actor *actorB = worldB->CreateActor(actorId);
    ASSERT_TRUE(sourceB.RestoreActorState(actorId, blob));

    auto *compB = actorB->GetComponent<ReplComponent>();
    ASSERT_NE(compB, nullptr);
    EXPECT_FLOAT_EQ(compB->GetX(), 13.5f);
    EXPECT_FLOAT_EQ(compB->GetY(), -7.25f);
    auto *dynB = actorB->GetComponent<DynamicReplicatedComponent>();
    ASSERT_NE(dynB, nullptr);
    int64_t restoredScore = 0;
    ASSERT_TRUE(dynB->GetInt64(dynB->FindSlot("score"), restoredScore));
    EXPECT_EQ(restoredScore, 9999);
}
