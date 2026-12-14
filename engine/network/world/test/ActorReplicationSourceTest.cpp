//
// Created on 2026/10/03.
//

#include <network/replication/ReplicationHost.h>
#include <network/replication/ReplicationSnapshot.h>
#include <network/world/ActorReplicationSource.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>
#include <network/world/NetworkRpcHost.h>
#include <network/world/NetworkScriptFacade.h>
#include <network/world/NetworkWorldHost.h>
#include <network/world/NetworkWorldSession.h>
#include <network/world/NetworkWorldSubSystem.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/WorldSubSystemRegistry.h>

#include "LoopbackBackend.h"

#include <gtest/gtest.h>

#include <memory>

using namespace sky;
using namespace sky::net;

namespace {

    struct ReplData {
        float x      = 0.f;
        float y      = 0.f;
        float hidden = 0.f;
    };

    class ReplComponent : public ComponentAdaptor<ReplData> {
    public:
        COMPONENT_RUNTIME_INFO(ReplComponent)

        static int  SetterCalls;
        static bool LastApplyGuard;

        static void Reflect(SerializationContext *context)
        {
            context->Register<ReplData>("ReplTestData").Member<&ReplData::x>("x").Member<&ReplData::y>("y").Member<&ReplData::hidden>("hidden");

            REGISTER_BEGIN(ReplComponent, context)
            REGISTER_MEMBER(X, SetX, GetX)
            SET_REPLICATED() REGISTER_MEMBER(Y, SetY, GetY) SET_REPLICATED() REGISTER_MEMBER(Hidden, SetHidden, GetHidden);
        }

        void SetX(float v)
        {
            data.x = v;
            ++SetterCalls;
            LastApplyGuard = IsApplyingReplication();
        }
        float GetX() const
        {
            return data.x;
        }

        void SetY(float v)
        {
            data.y = v;
        }
        float GetY() const
        {
            return data.y;
        }

        void SetHidden(float v)
        {
            data.hidden = v;
        }
        float GetHidden() const
        {
            return data.hidden;
        }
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

    EXPECT_EQ(fields, 2u); // X and Y replicated, hidden not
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
    EXPECT_FLOAT_EQ(clientComp->GetHidden(), 0.f); // unmarked field never replicated
    EXPECT_EQ(ReplComponent::SetterCalls, 1);
    EXPECT_TRUE(ReplComponent::LastApplyGuard); // apply guard active during the setter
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

    // The host spawns the actor shell with the same identity; the source adds the replica component.
    client->CreateActor(id);

    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(clientSource, message, sequence));

    auto *cComp = client->GetActorByUuid(id)->GetComponent<ReplComponent>();
    ASSERT_NE(cComp, nullptr);
    EXPECT_FLOAT_EQ(cComp->GetX(), 3.f);
    EXPECT_FLOAT_EQ(cComp->GetY(), 4.f);
    EXPECT_FLOAT_EQ(cComp->GetHidden(), 0.f); // not replicated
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
    EXPECT_EQ(first, second); // stable across calls

    // Stable relative order under removal: remaining entities keep their relative position.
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

    // Constructed before any actor exists; the index is driven by world events.
    ActorReplicationSource source(*world);
    source.RegisterComponent(typeId, REPL_TYPE);

    const Uuid id    = Uuid::CreateWithSeed(555);
    auto      *actor = world->CreateActor(id);
    actor->AddComponent<ReplComponent>();

    const auto entity = ActorReplicationSource::EntityIdFor(id);
    ASSERT_NE(source.CreateReplica(entity, REPL_TYPE), nullptr);

    // Detach drops the actor from the index; re-attach restores it.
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
    EXPECT_FLOAT_EQ(comp->GetY(), 2.f); // untouched by field 0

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

    const Uuid idA = Uuid::CreateWithSeed(101);
    const Uuid idB = Uuid::CreateWithSeed(202);
    auto      *compA = server->CreateActor(idA)->AddComponent<ReplComponent>();
    auto      *compB = server->CreateActor(idB)->AddComponent<ReplComponent>();
    ASSERT_NE(compA, nullptr);
    ASSERT_NE(compB, nullptr);
    compA->SetX(1.f);
    compB->SetX(2.f);

    const Uuid typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    ActorReplicationSource serverSource(*server);
    serverSource.RegisterComponent(typeId, REPL_TYPE);

    client->CreateActor(idA);
    client->CreateActor(idB);
    ActorReplicationSource clientSource(*client);
    clientSource.RegisterComponent(typeId, REPL_TYPE);

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;
    EncodedRecordCache cache;
    std::vector<std::vector<uint8_t>> messages;

    SnapshotCodec::BuildStateMessages(serverSource, state, config, 1, ConnectionId{1, 1}, messages, &cache);
    ASSERT_EQ(messages.size(), 1u);
    SnapshotSequence applied = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(clientSource, messages[0], applied));
    EXPECT_EQ(applied, 1u);
    SnapshotCodec::Acknowledge(state, applied);

    // Idle tick produces no message and preserves lastSent == 1.
    SnapshotCodec::BuildStateMessages(serverSource, state, config, state.lastSent + 1, ConnectionId{1, 1}, messages,
                                      &cache);
    EXPECT_TRUE(messages.empty());
    EXPECT_EQ(state.lastSent, 1u);

    // Subsequent change emits contiguous delta sequence 2.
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
    const Uuid id    = Uuid::CreateWithSeed(808);
    auto      *actor = world->CreateActor(id);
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
    sky::net::test::LoopbackBackend serverBackend;
    sky::net::test::LoopbackBackend clientBackend;
    ASSERT_TRUE(serverBackend.Init());
    ASSERT_TRUE(clientBackend.Init());

    NetworkHostConfig sCfg;
    sCfg.role = NetworkRole::Server;
    NetworkHost serverHost(sCfg);
    serverHost.SetServer(true);
    serverHost.AttachBackend(NetworkRole::Server, &serverBackend);
    serverHost.Listen(NetworkAddress::Parse("loopback:9610"));

    NetworkHostConfig cCfg;
    cCfg.role = NetworkRole::Client;
    NetworkHost clientHost(cCfg);
    clientHost.AttachBackend(NetworkRole::Client, &clientBackend);

    std::unique_ptr<World> serverWorld(World::CreateWorld());
    std::unique_ptr<World> clientWorld(World::CreateWorld());

    const Uuid typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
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

    // Deliver the spawn message during network update: actor MUST NOT be created yet.
    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    EXPECT_EQ(clientWorld->GetActorByUuid(actorId), nullptr);
    EXPECT_EQ(clientWorldHost.PendingOpCount(), 1u);

    // Apply safely after World::Tick(); actor now exists with exact authoritative UUID.
    EXPECT_EQ(clientWorldHost.PostTickApply(), 1u);
    ASSERT_NE(clientWorld->GetActorByUuid(actorId), nullptr);

    // State snapshot now replicates component fields onto the spawned replica actor.
    serverRepl.Update(1.0 / 30.0);
    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    auto *cComp = clientWorld->GetActorByUuid(actorId)->GetComponent<ReplComponent>();
    ASSERT_NE(cComp, nullptr);
    EXPECT_FLOAT_EQ(cComp->GetX(), 12.5f);

    // Despawn is also deferred until PostTickApply.
    serverWorldHost.BroadcastActorDespawn(actorId);
    for (int i = 0; i < 4; ++i) {
        serverHost.Update();
        clientHost.Update();
    }
    EXPECT_NE(clientWorld->GetActorByUuid(actorId), nullptr);
    EXPECT_EQ(clientWorldHost.PostTickApply(), 1u);
    EXPECT_EQ(clientWorld->GetActorByUuid(actorId), nullptr);
}

TEST(NetworkWorldSubSystemTest, RegistersValidatesAndAttachesToWorld)
{
    ASSERT_TRUE(RegisterNetworkWorldSubSystem());
    const auto *reg = WorldSubSystemRegistry::Get().GetRegistration(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()));
    ASSERT_NE(reg, nullptr);

    NetworkWorldConfig badCfg;
    badCfg.tickRateHz = 0;
    std::string error;
    EXPECT_FALSE(reg->validate(Any(badCfg), error));
    EXPECT_FALSE(error.empty());

    NetworkWorldConfig okCfg;
    okCfg.server     = true;
    okCfg.tickRateHz = 30;
    error.clear();
    EXPECT_TRUE(reg->validate(Any(okCfg), error));

    std::unique_ptr<World> world(World::CreateWorld());
    auto sub = WorldSubSystemRegistry::Get().Create(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()), *world, Any(okCfg));
    ASSERT_NE(sub, nullptr);
    auto *rawSub = static_cast<NetworkWorldSubSystem *>(sub.get());
    world->AddSubSystem(Name(NETWORK_WORLD_SUBSYSTEM_NAME.data()), sub.release());
    EXPECT_NE(rawSub->GetHost(), nullptr);
    EXPECT_NE(rawSub->GetSource(), nullptr);
    EXPECT_NE(rawSub->GetReplicationHost(), nullptr);
    EXPECT_NE(rawSub->GetWorldHost(), nullptr);
    world->Tick(1.0f / 30.0f);
    EXPECT_EQ(rawSub->PostTickApply(), 0u);

    world.reset();
    UnregisterNetworkWorldSubSystem();
}

TEST(ActorReplicationSourceTest, QuantizedFieldSpecShrinksWirePayloadAndRoundTrips)
{
    std::unique_ptr<World> server(World::CreateWorld());
    std::unique_ptr<World> client(World::CreateWorld());

    const Uuid id = Uuid::CreateWithSeed(909);
    auto      *sComp = server->CreateActor(id)->AddComponent<ReplComponent>();
    ASSERT_NE(sComp, nullptr);
    sComp->SetX(12.75f);
    sComp->SetY(-3.5f);
    client->CreateActor(id)->AddComponent<ReplComponent>();

    const Uuid typeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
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

    // Type mismatch or invalid bounds must be rejected by SetFieldQuantization.
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedVec3_16, -10.0f, 10.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::QuatSmallestThree48, 0.0f, 0.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, 10.0f, 10.0f}));
    EXPECT_FALSE(serverSource.SetFieldQuantization(REPL_TYPE, {"X", FieldQuantizeKind::BoundedFloat16, 20.0f, 10.0f}));
}

TEST(NetworkPhase4WorldTest, NetIdentityRolesAndOnRepFireOnClientSpawnAndUpdate)
{
    test::LoopbackBackend srvBackend;
    test::LoopbackBackend cliBackend;
    srvBackend.Init();
    cliBackend.Init();

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliWorld(World::CreateWorld());

    NetworkWorldSessionConfig srvCfg;
    srvCfg.server      = true;
    srvCfg.bindAddress = "127.0.0.1:42101";
    NetworkWorldSession srvSession;
    ASSERT_TRUE(srvSession.Start(*srvWorld, srvCfg, &srvBackend, true));

    NetworkWorldSessionConfig cliCfg;
    cliCfg.server         = false;
    cliCfg.connectAddress = "127.0.0.1:42101";
    NetworkWorldSession cliSession;
    ASSERT_TRUE(cliSession.Start(*cliWorld, cliCfg, &cliBackend, false));

    const Uuid replTypeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    srvSession.GetSource()->RegisterComponent(replTypeId, REPL_TYPE);
    cliSession.GetSource()->RegisterComponent(replTypeId, REPL_TYPE);

    std::vector<std::string> onRepFields;
    bool                     sawApplyingScope = false;
    cliSession.GetSource()->SetOnRepCallback([&](ReplicatedEntityId, const Uuid &, std::string_view fieldName) {
        onRepFields.emplace_back(fieldName);
        if (IsApplyingReplication()) {
            sawApplyingScope = true;
        }
    });

    // Establish session handshake so client learns localSession.
    for (int i = 0; i < 6; ++i) {
        srvSession.PreWorldTick();
        cliSession.PreWorldTick();
    }
    const SessionId cliSessionId = cliSession.GetWorldHost()->GetLocalSession();
    ASSERT_TRUE(IsValid(cliSessionId));

    const Uuid ownedUuid  = Uuid::CreateWithSeed(1001);
    const Uuid remoteUuid = Uuid::CreateWithSeed(1002);
    auto      *ownedComp  = srvWorld->CreateActor(ownedUuid)->AddComponent<ReplComponent>();
    ownedComp->SetX(42.0f);
    srvWorld->CreateActor(remoteUuid)->AddComponent<ReplComponent>();

    srvSession.GetWorldHost()->BroadcastActorSpawn(ownedUuid, 77u, cliSessionId);
    srvSession.GetWorldHost()->BroadcastActorSpawn(remoteUuid, 88u, SessionId{99999});

    for (int i = 0; i < 4; ++i) {
        srvSession.PreWorldTick();
        cliSession.PreWorldTick();
        cliSession.PostTickApply();
        srvSession.PostWorldTick(1.0 / 30.0);
        cliSession.PostWorldTick(1.0 / 30.0);
    }

    Actor *cliOwned  = cliWorld->GetActorByUuid(ownedUuid);
    Actor *cliRemote = cliWorld->GetActorByUuid(remoteUuid);
    ASSERT_NE(cliOwned, nullptr);
    ASSERT_NE(cliRemote, nullptr);

    const auto *ownedId = cliOwned->GetComponent<NetIdentityComponent>();
    const auto *remId   = cliRemote->GetComponent<NetIdentityComponent>();
    ASSERT_NE(ownedId, nullptr);
    ASSERT_NE(remId, nullptr);
    EXPECT_EQ(ownedId->GetNetRole(), NetAuthorityRole::AutonomousProxy);
    EXPECT_TRUE(ownedId->IsLocallyOwned(cliSessionId));
    EXPECT_EQ(ownedId->GetArchetypeTag(), 77u);
    EXPECT_EQ(remId->GetNetRole(), NetAuthorityRole::SimulatedProxy);
    EXPECT_FALSE(remId->IsLocallyOwned(cliSessionId));
    EXPECT_EQ(remId->GetArchetypeTag(), 88u);

    EXPECT_TRUE(sawApplyingScope);
    EXPECT_FALSE(onRepFields.empty());
    ASSERT_NE(cliOwned->GetComponent<ReplComponent>(), nullptr);
    EXPECT_FLOAT_EQ(cliOwned->GetComponent<ReplComponent>()->GetX(), 42.0f);
}

TEST(NetworkPhase4WorldTest, GameplayRpcEnforcesOwnershipAndRoutesServerClientMulticast)
{
    test::LoopbackBackend srvBackend;
    test::LoopbackBackend cliABackend;
    test::LoopbackBackend cliBBackend;
    srvBackend.Init();
    cliABackend.Init();
    cliBBackend.Init();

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

    // Non-owner client B calling owner-required Server RPC must be rejected.
    const std::vector<uint8_t> badPayload{0x11};
    ASSERT_EQ(cliBSession.GetRpcHost()->CallServerRpc(entityId, "Weapon.Fire", badPayload), NetResult::Ok);
    pumpAll();
    EXPECT_EQ(srvFireCalls, 0u);
    EXPECT_EQ(srvSession.GetRpcHost()->GetStats().rejected, 1u);

    // Owner client A calling Server RPC succeeds.
    const std::vector<uint8_t> goodPayload{0x5A};
    ASSERT_EQ(cliASession.GetRpcHost()->CallServerRpc(entityId, "Weapon.Fire", goodPayload), NetResult::Ok);
    pumpAll();
    EXPECT_EQ(srvFireCalls, 1u);
    EXPECT_EQ(lastServerByte, 0x5Au);

    // Owner Client RPC routes strictly to client A.
    ASSERT_EQ(srvSession.GetRpcHost()->CallOwnerClientRpc(entityId, NetworkRpcHost::RpcIdFor("Hud.Damage"), goodPayload),
              NetResult::Ok);
    // Multicast RPC delivers to both A and B.
    EXPECT_EQ(srvSession.GetRpcHost()->CallMulticastRpc(entityId, NetworkRpcHost::RpcIdFor("Vfx.Burst"), goodPayload),
              2u);
    pumpAll();
    EXPECT_EQ(cliADmgCalls, 1u);
    EXPECT_EQ(cliBDmgCalls, 0u);
    EXPECT_EQ(cliAVfxCalls, 1u);
    EXPECT_EQ(cliBVfxCalls, 1u);
}

TEST(NetworkPhase4WorldTest, DynamicComponentReplicatesFieldDeltasAndScriptFacadePollsEvents)
{
    test::LoopbackBackend srvBackend;
    test::LoopbackBackend cliBackend;
    srvBackend.Init();
    cliBackend.Init();

    std::unique_ptr<World> srvWorld(World::CreateWorld());
    std::unique_ptr<World> cliWorld(World::CreateWorld());

    NetworkWorldSession srvSession;
    NetworkWorldSession cliSession;

    NetworkWorldSessionConfig srvCfg;
    srvCfg.server      = true;
    srvCfg.bindAddress = "127.0.0.1:42103";
    ASSERT_TRUE(srvSession.Start(*srvWorld, srvCfg, &srvBackend, true));

    NetworkWorldSessionConfig cliCfg;
    cliCfg.server         = false;
    cliCfg.connectAddress = "127.0.0.1:42103";
    ASSERT_TRUE(cliSession.Start(*cliWorld, cliCfg, &cliBackend, false));

    constexpr ReplicationTypeId DYN_REPL_TYPE = 333;
    srvSession.GetSource()->RegisterDynamicComponent(DYN_REPL_TYPE);
    cliSession.GetSource()->RegisterDynamicComponent(DYN_REPL_TYPE);

    NetworkScriptFacade srvFacade;
    NetworkScriptFacade cliFacade;
    ASSERT_TRUE(srvFacade.Attach(srvSession));
    ASSERT_TRUE(cliFacade.Attach(cliSession));
    ASSERT_TRUE(srvFacade.RegisterScriptRpc("Script.Ping", static_cast<uint8_t>(RpcKind::Server), false));

    for (int i = 0; i < 6; ++i) {
        srvSession.PreWorldTick();
        cliSession.PreWorldTick();
    }
    const auto cliConnectEvents = cliFacade.PollEvents();
    const auto srvConnectEvents = srvFacade.PollEvents();
    ASSERT_FALSE(cliConnectEvents.empty());
    ASSERT_FALSE(srvConnectEvents.empty());
    const uint64_t cliHandle = cliConnectEvents.front().connectionHandle;
    ASSERT_NE(cliHandle, 0u);

    const Uuid actorUuid = Uuid::CreateWithSeed(3001);
    const ReplicatedEntityId entityId = ActorReplicationSource::EntityIdFor(actorUuid);

    auto *srvDyn = srvWorld->CreateActor(actorUuid)->AddComponent<DynamicReplicatedComponent>();
    auto *cliDyn = cliWorld->CreateActor(actorUuid)->AddComponent<DynamicReplicatedComponent>();
    ASSERT_NE(srvDyn, nullptr);
    ASSERT_NE(cliDyn, nullptr);

    const uint32_t hpSlot   = srvDyn->DeclareSlot("hp", DynamicFieldType::Float);
    const uint32_t nameSlot = srvDyn->DeclareSlot("name", DynamicFieldType::String);
    const uint32_t posSlot  = srvDyn->DeclareSlot("pos", DynamicFieldType::Vec3);
    ASSERT_EQ(cliDyn->DeclareSlot("hp", DynamicFieldType::Float), hpSlot);
    ASSERT_EQ(cliDyn->DeclareSlot("name", DynamicFieldType::String), nameSlot);
    ASSERT_EQ(cliDyn->DeclareSlot("pos", DynamicFieldType::Vec3), posSlot);

    ASSERT_TRUE(srvDyn->SetFloat(hpSlot, 85.5f));
    ASSERT_TRUE(srvDyn->SetString(nameSlot, "Hero"));
    ASSERT_TRUE(srvDyn->SetVec3(posSlot, Vector3{1.0f, 2.0f, 3.0f}));

    // Replicate dynamic fields and send user-channel bytes + script RPC through the value-handle facade.
    ASSERT_TRUE(cliFacade.SendBytes(cliHandle, CHANNEL_USER_BASE, {0xDE, 0xAD}, true));
    ASSERT_TRUE(cliFacade.CallServerRpc(entityId, "Script.Ping", {0x42}));

    for (int i = 0; i < 4; ++i) {
        srvSession.PreWorldTick();
        cliSession.PreWorldTick();
        srvSession.PostWorldTick(1.0 / 30.0);
        cliSession.PostWorldTick(1.0 / 30.0);
    }

    float       gotHp   = 0.0f;
    std::string gotName;
    Vector3     gotPos{};
    ASSERT_TRUE(cliDyn->GetFloat(hpSlot, gotHp));
    ASSERT_TRUE(cliDyn->GetString(nameSlot, gotName));
    ASSERT_TRUE(cliDyn->GetVec3(posSlot, gotPos));
    EXPECT_FLOAT_EQ(gotHp, 85.5f);
    EXPECT_EQ(gotName, "Hero");
    EXPECT_FLOAT_EQ(gotPos.z, 3.0f);

    const auto srvEvents = srvFacade.PollEvents();
    bool sawUserMsg = false;
    bool sawRpc     = false;
    for (const auto &ev : srvEvents) {
        if (ev.kind == static_cast<uint8_t>(ScriptNetworkEventKind::Message) && ev.channel == CHANNEL_USER_BASE &&
            ev.payload == std::vector<uint8_t>{0xDE, 0xAD}) {
            sawUserMsg = true;
        }
        if (ev.kind == static_cast<uint8_t>(ScriptNetworkEventKind::Rpc) &&
            ev.rpcId == NetworkRpcHost::RpcIdFor("Script.Ping") && ev.payload == std::vector<uint8_t>{0x42}) {
            sawRpc = true;
        }
    }
    EXPECT_TRUE(sawUserMsg);
    EXPECT_TRUE(sawRpc);

    // Mutate only hp and verify OnRep fires for "hp" via NetworkScriptFacade::PollEvents().
    (void)cliFacade.PollEvents();
    ASSERT_TRUE(srvDyn->SetFloat(hpSlot, 50.0f));
    for (int i = 0; i < 3; ++i) {
        srvSession.PreWorldTick();
        cliSession.PreWorldTick();
        srvSession.PostWorldTick(1.0 / 30.0);
        cliSession.PostWorldTick(1.0 / 30.0);
    }
    ASSERT_TRUE(cliDyn->GetFloat(hpSlot, gotHp));
    EXPECT_FLOAT_EQ(gotHp, 50.0f);
    bool sawHpOnRep = false;
    for (const auto &ev : cliFacade.PollEvents()) {
        if (ev.kind == static_cast<uint8_t>(ScriptNetworkEventKind::OnRep) && ev.fieldName == "hp") {
            sawHpOnRep = true;
        }
    }
    EXPECT_TRUE(sawHpOnRep);
    EXPECT_NE(cliFacade.GetLocalSessionId(), 0u);
    EXPECT_TRUE(srvFacade.IsServer());
    EXPECT_FALSE(cliFacade.IsServer());
}

TEST(NetworkPhase4WorldTest, LateJoinInitialSyncAutoAoIAndInterestedMulticastRpc)
{
    test::LoopbackBackend srvBackend;
    test::LoopbackBackend cliNearBackend;
    test::LoopbackBackend cliFarBackend;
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

    // Spawn an authoritative actor BEFORE clients join -> late-joining clients must receive it automatically.
    const Uuid worldBeaconId = Uuid::CreateWithSeed(4001);
    Actor     *beaconActor   = srvWorld->CreateActor(worldBeaconId);
    auto      *beaconTrans   = beaconActor->GetComponent<TransformComponent>();
    ASSERT_NE(beaconTrans, nullptr);
    beaconTrans->SetLocalTranslation(Vector3{0.0f, 0.0f, 0.0f});
    srvSession.GetWorldHost()->BroadcastActorSpawn(worldBeaconId, 77u);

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
    pump(4);

    // Both late-joining clients automatically received worldBeaconId with archetypeTag == 77.
    Actor *nearBeacon = cliNearWorld->GetActorByUuid(worldBeaconId);
    Actor *farBeacon  = cliFarWorld->GetActorByUuid(worldBeaconId);
    ASSERT_NE(nearBeacon, nullptr);
    ASSERT_NE(farBeacon, nullptr);
    ASSERT_NE(nearBeacon->GetComponent<NetIdentityComponent>(), nullptr);
    EXPECT_EQ(nearBeacon->GetComponent<NetIdentityComponent>()->GetArchetypeTag(), 77u);

    // Give near client an owned actor at x=5 and far client an owned actor at x=500 for automatic AoI tracking.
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

    // Tick once so autoSyncViewerInterest + spatialIndex populate visibleEntities per connection.
    pump(3);

    uint32_t nearMulticastHits = 0;
    uint32_t farMulticastHits  = 0;
    cliNearSession.GetRpcHost()->RegisterHandler("Beacon.Pulse", RpcKind::Multicast, false,
                                                 [&](const RpcContext &, std::span<const uint8_t>) { ++nearMulticastHits; });
    cliFarSession.GetRpcHost()->RegisterHandler("Beacon.Pulse", RpcKind::Multicast, false,
                                                [&](const RpcContext &, std::span<const uint8_t>) { ++farMulticastHits; });

    const ReplicatedEntityId beaconEntity = ActorReplicationSource::EntityIdFor(worldBeaconId);
    const std::vector<uint8_t> pulse{0x7F};
    const uint32_t sent = srvSession.GetRpcHost()->CallMulticastRpcForInterested(
        beaconEntity, "Beacon.Pulse", pulse, *srvSession.GetReplicationHost());
    EXPECT_EQ(sent, 1u);
    pump(3);

    EXPECT_EQ(nearMulticastHits, 1u);
    EXPECT_EQ(farMulticastHits, 0u);
}

TEST(NetworkPhase4WorldTest, CaptureAndRestoreActorStatePreservesReflectedAndDynamicComponents)
{
    std::unique_ptr<World> worldA(World::CreateWorld());
    std::unique_ptr<World> worldB(World::CreateWorld());

    const Uuid replTypeId = TypeInfoObj<ReplComponent>::Get()->RtInfo()->registeredId;
    constexpr ReplicationTypeId DYN_TYPE = 444;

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
    auto *dynA = actorA->AddComponent<DynamicReplicatedComponent>();
    const uint32_t scoreSlot = dynA->DeclareSlot("score", DynamicFieldType::Int64);
    ASSERT_TRUE(dynA->SetInt64(scoreSlot, 9999));

    std::vector<uint8_t> blob;
    ASSERT_TRUE(sourceA.CaptureActorState(actorId, blob));
    ASSERT_FALSE(blob.empty());

    Actor *actorB = worldB->CreateActor(actorId);
    auto  *dynB   = actorB->AddComponent<DynamicReplicatedComponent>();
    ASSERT_EQ(dynB->DeclareSlot("score", DynamicFieldType::Int64), scoreSlot);
    ASSERT_TRUE(sourceB.RestoreActorState(actorId, blob));

    auto *compB = actorB->GetComponent<ReplComponent>();
    ASSERT_NE(compB, nullptr);
    EXPECT_FLOAT_EQ(compB->GetX(), 13.5f);
    EXPECT_FLOAT_EQ(compB->GetY(), -7.25f);
    int64_t restoredScore = 0;
    ASSERT_TRUE(dynB->GetInt64(scoreSlot, restoredScore));
    EXPECT_EQ(restoredScore, 9999);
}
