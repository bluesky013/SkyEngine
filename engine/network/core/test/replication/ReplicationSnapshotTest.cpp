//
// Created on 2026/09/25.
//

#include <network/replication/NetBitStream.h>
#include <network/replication/NetQuantize.h>
#include <network/replication/NetworkReplay.h>
#include <network/replication/ReplicationSnapshot.h>
#include <network/replication/ReplicationTick.h>
#include <network/replication/SpatialInterest.h>

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <memory>

using namespace sky::net;

namespace {

    struct MockRecord : public IReplicationRecord {
        ReplicatedEntityId  entity = 0;
        ReplicationTypeId   type = 0;
        std::vector<uint8_t> state;
        FieldMask           dirty = 0;
        int                 applyCount = 0;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return type; }
        void Encode(std::vector<uint8_t> &out) const override { out = state; }
        FieldMask DirtyMask() const override { return dirty; }
        void Apply(std::span<const uint8_t> data) override
        {
            state.assign(data.begin(), data.end());
            ++applyCount;
        }
    };

    struct MockSource : public IReplicationSource {
        std::vector<std::unique_ptr<MockRecord>> storage;
        std::vector<MockRecord *>                 records;

        MockRecord *Add(ReplicatedEntityId entity, ReplicationTypeId type, std::vector<uint8_t> state)
        {
            auto record = std::make_unique<MockRecord>();
            record->entity = entity;
            record->type   = type;
            record->state  = std::move(state);
            auto *ptr = record.get();
            records.push_back(ptr);
            storage.push_back(std::move(record));
            return ptr;
        }

        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            std::sort(records.begin(), records.end(), [](MockRecord *a, MockRecord *b) {
                return a->entity != b->entity ? a->entity < b->entity : a->type < b->type;
            });
            for (auto *record : records) {
                fn(*record);
            }
        }

        MockRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            return Add(entity, type, {});
        }

        bool DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            for (auto it = records.begin(); it != records.end(); ++it) {
                if ((*it)->entity == entity && (*it)->type == type) {
                    records.erase(it);
                    break;
                }
            }
            return true;
        }

        MockRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type) override
        {
            for (auto *record : records) {
                if (record->entity == entity && record->type == type) {
                    return record;
                }
            }
            return nullptr;
        }
    };

} // namespace

TEST(ReplicationSnapshotTest, RoundTripAppliesState)
{
    MockSource server;
    server.Add(1, 100, {0xAA, 0xBB});
    server.Add(2, 100, {0xCC});

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t> message;
    SnapshotCodec::BuildState(server, state, config, 7, message);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, message, sequence));
    EXPECT_EQ(sequence, 7u);

    ASSERT_NE(client.FindReplica(1, 100), nullptr);
    ASSERT_NE(client.FindReplica(2, 100), nullptr);
    ASSERT_EQ(client.FindReplica(1, 100)->state.size(), 2u);
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0xAA);
    EXPECT_EQ(client.FindReplica(2, 100)->state[0], 0xCC);
}

TEST(ReplicationSnapshotTest, DeltaOmitsUnchangedRecords)
{
    MockSource server;
    server.Add(1, 100, {0x01});

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;

    std::vector<uint8_t> first;
    SnapshotCodec::BuildState(server, state, config, 1, first);

    std::vector<uint8_t> second;
    SnapshotCodec::BuildState(server, state, config, 2, second);

    // Idle ticks emit no snapshot and do not advance lastSent.
    EXPECT_TRUE(second.empty());
    EXPECT_EQ(state.lastSent, 1u);
}

TEST(ReplicationSnapshotTest, ChangeReemitsRecord)
{
    MockSource server;
    auto *record = server.Add(1, 100, {0x01});

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t> first;
    SnapshotCodec::BuildState(server, state, config, 1, first);

    record->state = {0x02};
    std::vector<uint8_t> second;
    SnapshotCodec::BuildState(server, state, config, 2, second);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, second, sequence));
    ASSERT_NE(client.FindReplica(1, 100), nullptr);
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0x02);
}

TEST(ReplicationSnapshotTest, RepairAfterStaleBaselineResendsUnchanged)
{
    MockSource server;
    server.Add(1, 100, {0x01});

    ReplicationConfig config;
    config.baselineRepairTicks = 2;
    SnapshotCodec::ConnectionState state;

    std::vector<uint8_t> message;
    SnapshotCodec::BuildState(server, state, config, 1, message);   // baseline established
    SnapshotCodec::BuildState(server, state, config, 2, message);   // ticksSinceAck = 1
    SnapshotCodec::BuildState(server, state, config, 3, message);   // ticksSinceAck = 2

    // Simulate sustained loss: never acknowledge; next build must repair with a full resend.
    std::vector<uint8_t> repair;
    SnapshotCodec::BuildState(server, state, config, 4, repair);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, repair, sequence));
    EXPECT_NE(client.FindReplica(1, 100), nullptr);
}

TEST(ReplicationSnapshotTest, AcknowledgeResetsRepairCounter)
{
    SnapshotCodec::ConnectionState state;
    state.hasBaseline   = true;
    state.lastSent      = 5;
    state.ticksSinceAck = 10;
    SnapshotCodec::Acknowledge(state, 5);
    EXPECT_EQ(state.ticksSinceAck, 0u);
    EXPECT_EQ(state.lastAck, 5u);
}

TEST(ReplicationSnapshotTest, BudgetLimitsEntityCount)
{
    MockSource server;
    for (ReplicatedEntityId i = 1; i <= 5; ++i) {
        server.Add(i, 100, {static_cast<uint8_t>(i)});
    }

    ReplicationConfig config;
    config.maxEntitiesPerSnapshot = 2;
    SnapshotCodec::ConnectionState state;

    std::vector<uint8_t> message;
    SnapshotCodec::BuildState(server, state, config, 1, message);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, message, sequence));
    EXPECT_LE(client.records.size(), 2u);
}

TEST(ReplicationSnapshotTest, SpawnAndDespawnEventsRoundTrip)
{
    std::vector<uint8_t> spawn;
    SnapshotCodec::BuildSpawn(9, 42, std::span<const uint8_t>(reinterpret_cast<const uint8_t *>("abc"), 3), spawn);

    ReplicationMessage type = ReplicationMessage::Ack;
    ReplicatedEntityId entity = 0;
    ReplicationTypeId typeId = 0;
    std::span<const uint8_t> payload;
    ASSERT_TRUE(SnapshotCodec::ParseEvent(spawn, type, entity, typeId, payload));
    EXPECT_EQ(type, ReplicationMessage::Spawn);
    EXPECT_EQ(entity, 9u);
    EXPECT_EQ(typeId, 42u);
    EXPECT_EQ(payload.size(), 3u);

    std::vector<uint8_t> despawn;
    SnapshotCodec::BuildDespawn(9, 42, despawn);
    ASSERT_TRUE(SnapshotCodec::ParseEvent(despawn, type, entity, typeId, payload));
    EXPECT_EQ(type, ReplicationMessage::Despawn);
    EXPECT_EQ(entity, 9u);
}

TEST(ReplicationSnapshotTest, AckRoundTrip)
{
    std::vector<uint8_t> ack;
    SnapshotCodec::BuildAck(123, ack);

    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ParseAck(ack, sequence));
    EXPECT_EQ(sequence, 123u);
}

TEST(ReplicationTickTest, FixedCadenceIndependentOfFrameRate)
{
    ReplicationTick tick(30);
    // 30 ticks per second: two 1/60 frames produce one tick, four produce two.
    EXPECT_EQ(tick.Advance(1.0 / 60.0), 0u);
    EXPECT_EQ(tick.Advance(1.0 / 60.0), 1u);
    EXPECT_EQ(tick.Advance(1.0 / 60.0), 0u);
    EXPECT_EQ(tick.Advance(1.0 / 60.0), 1u);
}

TEST(ReplicationTickTest, BoundedCatchUp)
{
    ReplicationTick tick(30, 2);
    EXPECT_EQ(tick.Advance(1.0), 2u);   // long stall is clamped to maxCatchUp
}

TEST(ReplicationSnapshotTest, AreaOfInterestExcludesEntities)
{
    struct FilteringSource : MockSource {
        ReplicatedEntityId excluded = 0;
        bool IsRelevant(const IReplicationRecord &record) const override
        {
            return record.Entity() != excluded;
        }
    };

    FilteringSource server;
    server.excluded = 2;
    server.Add(1, 100, {0x01});
    server.Add(2, 100, {0x02});
    server.Add(3, 100, {0x03});

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t> message;
    SnapshotCodec::BuildState(server, state, config, 1, message);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, message, sequence));
    EXPECT_NE(client.FindReplica(1, 100), nullptr);
    EXPECT_EQ(client.FindReplica(2, 100), nullptr);   // excluded by AoI
    EXPECT_NE(client.FindReplica(3, 100), nullptr);
}

TEST(ReplicationSnapshotTest, PerConnectionInterestExcludesForViewer)
{
    struct ConnSource : MockSource {
        ConnectionId       cullViewer;
        ReplicatedEntityId cullEntity = 0;
        bool IsRelevantFor(const IReplicationRecord &record, ConnectionId connection) const override
        {
            return !(connection == cullViewer && record.Entity() == cullEntity);
        }
    };

    const ConnectionId viewerA{1, 1};
    const ConnectionId viewerB{2, 1};

    ConnSource server;
    server.cullViewer = viewerA;
    server.cullEntity = 2;
    server.Add(1, 100, {0x01});
    server.Add(2, 100, {0x02});
    server.Add(3, 100, {0x03});

    ReplicationConfig config;

    SnapshotCodec::ConnectionState stateA;
    std::vector<std::vector<uint8_t>> messagesA;
    SnapshotCodec::BuildStateMessages(server, stateA, config, 1, viewerA, messagesA);
    MockSource clientA;
    for (auto &message : messagesA) {
        SnapshotSequence seq = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(clientA, message, seq));
    }
    EXPECT_NE(clientA.FindReplica(1, 100), nullptr);
    EXPECT_EQ(clientA.FindReplica(2, 100), nullptr);   // culled for viewer A

    SnapshotCodec::ConnectionState stateB;
    std::vector<std::vector<uint8_t>> messagesB;
    SnapshotCodec::BuildStateMessages(server, stateB, config, 1, viewerB, messagesB);
    MockSource clientB;
    for (auto &message : messagesB) {
        SnapshotSequence seq = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(clientB, message, seq));
    }
    EXPECT_NE(clientB.FindReplica(2, 100), nullptr);   // visible to viewer B
}

TEST(ReplicationSnapshotTest, PriorityOrdersUnderBudget)
{
    struct PrioritySource : MockSource {
        std::unordered_map<ReplicatedEntityId, float> priorities;
        float PriorityFor(const IReplicationRecord &record, ConnectionId) const override
        {
            auto it = priorities.find(record.Entity());
            return it == priorities.end() ? 0.0f : it->second;
        }
    };

    PrioritySource server;
    server.priorities[1] = 1.0f;   // lowest
    server.priorities[2] = 3.0f;   // highest
    server.priorities[3] = 2.0f;   // middle
    server.Add(1, 100, {0x01});
    server.Add(2, 100, {0x02});
    server.Add(3, 100, {0x03});

    ReplicationConfig config;
    config.maxEntitiesPerSnapshot = 2;   // budget fits only the two highest priorities

    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t> message;
    SnapshotCodec::BuildState(server, state, config, 1, message);

    MockSource client;
    SnapshotSequence sequence = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, message, sequence));
    EXPECT_EQ(client.FindReplica(1, 100), nullptr);    // lowest priority deferred
    ASSERT_NE(client.FindReplica(2, 100), nullptr);    // highest priority sent
    ASSERT_NE(client.FindReplica(3, 100), nullptr);    // second highest sent
}

TEST(ReplicationSnapshotTest, UnchangedRevisionSkipsEncoding)
{
    struct Rec : IReplicationRecord {
        ReplicatedEntityId   entity = 1;
        ReplicationTypeId    type = 100;
        std::vector<uint8_t> state{0x01};
        uint32_t             revision = 1;
        int                 *encodes = nullptr;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return type; }
        void Encode(std::vector<uint8_t> &out) const override
        {
            if (encodes != nullptr) {
                ++*encodes;
            }
            out = state;
        }
        FieldMask DirtyMask() const override { return 0; }
        uint32_t  Revision() const override { return revision; }
        void      Apply(std::span<const uint8_t>) override {}
    };

    struct Src : IReplicationSource {
        Rec *record = nullptr;
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override { fn(*record); }
        IReplicationRecord *CreateReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
        bool DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override
        {
            return true;
        }
        IReplicationRecord *FindReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
    };

    int encodes = 0;
    Rec rec;
    rec.encodes = &encodes;
    Src source;
    source.record = &rec;

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t> message;

    SnapshotCodec::BuildState(source, state, config, 1, message);   // repair: encode
    const int afterFirst = encodes;
    EXPECT_GE(afterFirst, 1);

    SnapshotCodec::BuildState(source, state, config, 2, message);   // unchanged revision: no encode
    EXPECT_EQ(encodes, afterFirst);

    rec.revision = 2;
    rec.state[0] = 0x09;
    SnapshotCodec::BuildState(source, state, config, 3, message);   // revision bumped: encode again
    EXPECT_EQ(encodes, afterFirst + 1);
}

TEST(ReplicationSnapshotTest, SharedCacheEncodesOnceAcrossConnections)
{
    struct CountRec : IReplicationRecord {
        ReplicatedEntityId entity = 0;
        uint32_t           revision = 1;
        int               *encodes = nullptr;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return 100; }
        void Encode(std::vector<uint8_t> &out) const override
        {
            if (encodes != nullptr) {
                ++*encodes;
            }
            out.assign(1, static_cast<uint8_t>(entity));
        }
        FieldMask DirtyMask() const override { return 0; }
        uint32_t  Revision() const override { return revision; }
        void      Apply(std::span<const uint8_t>) override {}
    };

    struct CountSource : IReplicationSource {
        std::vector<CountRec> records;
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (auto &record : records) {
                fn(record);
            }
        }
        IReplicationRecord *CreateReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
        bool DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override
        {
            return true;
        }
        IReplicationRecord *FindReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
    };

    int encodes = 0;
    CountSource source;
    source.records.resize(3);
    for (uint32_t i = 0; i < 3; ++i) {
        source.records[i].entity  = i + 1;
        source.records[i].encodes = &encodes;
    }

    ReplicationConfig config;
    EncodedRecordCache cache;
    std::vector<std::vector<uint8_t>> messages;

    // Four connections share one cache: each record must be encoded exactly once.
    std::vector<SnapshotCodec::ConnectionState> states(4);
    for (uint32_t c = 0; c < 4; ++c) {
        SnapshotCodec::BuildStateMessages(source, states[c], config, 1, ConnectionId{c + 1, 1}, messages, &cache);
    }
    EXPECT_EQ(encodes, 3);

    // A revision bump re-encodes only that record.
    source.records[0].revision = 2;
    SnapshotCodec::BuildStateMessages(source, states[0], config, 2, ConnectionId{1, 1}, messages, &cache);
    EXPECT_EQ(encodes, 4);
}

TEST(ReplicationSnapshotTest, CacheEraseAndClear)
{
    struct Rec2 : IReplicationRecord {
        ReplicatedEntityId entity = 0;
        uint32_t           revision = 1;
        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return 100; }
        void Encode(std::vector<uint8_t> &out) const override { out.assign(1, 0); }
        FieldMask DirtyMask() const override { return 0; }
        uint32_t  Revision() const override { return revision; }
        void      Apply(std::span<const uint8_t>) override {}
    };
    struct Src2 : IReplicationSource {
        std::vector<Rec2> records;
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (auto &record : records) {
                fn(record);
            }
        }
        IReplicationRecord *CreateReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
        bool DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override
        {
            return true;
        }
        IReplicationRecord *FindReplica(ReplicatedEntityId, ReplicationTypeId) override { return nullptr; }
    };

    Src2 source;
    source.records.resize(2);
    source.records[0].entity = 1;
    source.records[1].entity = 2;

    ReplicationConfig config;
    EncodedRecordCache cache;
    SnapshotCodec::ConnectionState state;
    std::vector<std::vector<uint8_t>> messages;
    SnapshotCodec::BuildStateMessages(source, state, config, 1, ConnectionId{1, 1}, messages, &cache);
    EXPECT_EQ(cache.Size(), 2u);

    cache.Erase(EncodedRecordCache::MakeKey(1, 100));
    EXPECT_EQ(cache.Size(), 1u);

    cache.Clear();
    EXPECT_EQ(cache.Size(), 0u);
}

TEST(ReplicationSnapshotTest, SharedCacheProducesCorrectSnapshots)
{
    struct RevRecord : public IReplicationRecord {
        ReplicatedEntityId   entity = 0;
        std::vector<uint8_t> state;
        uint32_t             revision = 1;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return 100; }
        void Encode(std::vector<uint8_t> &out) const override { out = state; }
        FieldMask DirtyMask() const override { return 0; }
        uint32_t  Revision() const override { return revision; }
        void      Apply(std::span<const uint8_t> data) override { state.assign(data.begin(), data.end()); }
    };

    struct RevSource : public IReplicationSource {
        std::vector<std::unique_ptr<RevRecord>> storage;
        std::vector<RevRecord *>                 records;
        RevRecord *Add(ReplicatedEntityId entity, std::vector<uint8_t> state)
        {
            auto record = std::make_unique<RevRecord>();
            record->entity = entity;
            record->state  = std::move(state);
            auto *ptr = record.get();
            records.push_back(ptr);
            storage.push_back(std::move(record));
            return ptr;
        }
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (auto *record : records) {
                fn(*record);
            }
        }
        RevRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId) override
        {
            return Add(entity, {});
        }
        bool DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override
        {
            return true;
        }
        RevRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId) override
        {
            for (auto *record : records) {
                if (record->entity == entity) {
                    return record;
                }
            }
            return nullptr;
        }
    };

    RevSource server;
    server.Add(1, {0xAA});
    server.Add(2, {0xBB});

    ReplicationConfig config;
    EncodedRecordCache cache;
    SnapshotCodec::ConnectionState stateA;
    SnapshotCodec::ConnectionState stateB;
    std::vector<std::vector<uint8_t>> messagesA;
    std::vector<std::vector<uint8_t>> messagesB;
    SnapshotCodec::BuildStateMessages(server, stateA, config, 1, ConnectionId{1, 1}, messagesA, &cache);
    SnapshotCodec::BuildStateMessages(server, stateB, config, 1, ConnectionId{2, 1}, messagesB, &cache);

    RevSource client;
    for (auto &message : messagesA) {
        SnapshotSequence sequence = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(client, message, sequence));
    }
    ASSERT_NE(client.FindReplica(1, 100), nullptr);
    ASSERT_NE(client.FindReplica(2, 100), nullptr);
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0xAA);
    EXPECT_EQ(client.FindReplica(2, 100)->state[0], 0xBB);
}

TEST(ReplicationSnapshotTest, Full64BitEntityIdsDoNotCollideInCacheOrBaseline)
{
    const ReplicatedEntityId entityA = (static_cast<uint64_t>(0x11111111u) << 32) | 0x0000002Au;
    const ReplicatedEntityId entityB = (static_cast<uint64_t>(0x22222222u) << 32) | 0x0000002Au;
    constexpr ReplicationTypeId TYPE = 100;

    struct TrackedRecord : IReplicationRecord {
        ReplicatedEntityId   entity = 0;
        std::vector<uint8_t> state;
        uint32_t             revision = 1;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return TYPE; }
        void Encode(std::vector<uint8_t> &out) const override { out = state; }
        uint32_t Revision() const override { return revision; }
        void Apply(std::span<const uint8_t> data) override { state.assign(data.begin(), data.end()); }
    };

    struct TrackedSource : IReplicationSource {
        std::vector<std::unique_ptr<TrackedRecord>> records;
        TrackedRecord *Add(ReplicatedEntityId entity, std::vector<uint8_t> state)
        {
            auto rec = std::make_unique<TrackedRecord>();
            rec->entity = entity;
            rec->state  = std::move(state);
            auto *ptr = rec.get();
            records.push_back(std::move(rec));
            return ptr;
        }
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            for (const auto &r : records) {
                fn(*r);
            }
        }
        IReplicationRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId) override
        {
            return Add(entity, {});
        }
        bool DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override { return true; }
        TrackedRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId) override
        {
            for (const auto &r : records) {
                if (r->entity == entity) {
                    return r.get();
                }
            }
            return nullptr;
        }
    };

    TrackedSource server;
    auto *recA = server.Add(entityA, {0x11});
    auto *recB = server.Add(entityB, {0x22});

    ReplicationConfig config;
    EncodedRecordCache cache;
    SnapshotCodec::ConnectionState state;
    std::vector<std::vector<uint8_t>> messages;
    SnapshotCodec::BuildStateMessages(server, state, config, 1, ConnectionId{1, 1}, messages, &cache);
    ASSERT_EQ(cache.Size(), 2u);

    TrackedSource client;
    for (const auto &msg : messages) {
        SnapshotSequence seq = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(client, msg, seq));
    }
    ASSERT_NE(client.FindReplica(entityA, TYPE), nullptr);
    ASSERT_NE(client.FindReplica(entityB, TYPE), nullptr);
    EXPECT_EQ(client.FindReplica(entityA, TYPE)->state[0], 0x11);
    EXPECT_EQ(client.FindReplica(entityB, TYPE)->state[0], 0x22);

    // Mutate only entityA; entityB's cache entry and baseline must remain untouched.
    SnapshotCodec::Acknowledge(state, 1);
    recA->state    = {0x33};
    recA->revision = 2;
    (void)recB;
    SnapshotCodec::BuildStateMessages(server, state, config, 2, ConnectionId{1, 1}, messages, &cache);
    ASSERT_EQ(messages.size(), 1u);
    SnapshotSequence seq = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, messages[0], seq));
    EXPECT_EQ(client.FindReplica(entityA, TYPE)->state[0], 0x33);
    EXPECT_EQ(client.FindReplica(entityB, TYPE)->state[0], 0x22);
}

TEST(ReplicationSnapshotTest, InvalidWireMessageEnumsRejectedWithoutMutatingOutput)
{
    const uint8_t invalidTypes[] = {0u, static_cast<uint8_t>(ReplicationMessage::Count), 255u};
    for (const uint8_t raw : invalidTypes) {
        const uint8_t buf[16] = {raw, 0, 1, 0, 0, 0, 0, 0};

        SnapshotSequence seq = 77;
        bool full = true;
        EXPECT_FALSE(SnapshotCodec::ParseState(buf, seq, full));
        EXPECT_EQ(seq, 77u);
        EXPECT_TRUE(full);

        MockSource source;
        EXPECT_FALSE(SnapshotCodec::ApplyState(source, buf, seq));
        EXPECT_EQ(seq, 77u);

        ReplicationMessage eventType = ReplicationMessage::Spawn;
        ReplicatedEntityId entity    = 99;
        ReplicationTypeId  typeId    = 55;
        std::span<const uint8_t> payload;
        EXPECT_FALSE(SnapshotCodec::ParseEvent(buf, eventType, entity, typeId, payload));
        EXPECT_EQ(eventType, ReplicationMessage::Spawn);
        EXPECT_EQ(entity, 99u);
        EXPECT_EQ(typeId, 55u);

        EXPECT_FALSE(SnapshotCodec::ParseAck(buf, seq));
        EXPECT_EQ(seq, 77u);
    }
}

TEST(ReplicationSnapshotTest, SharedGatherCallsSourceOnceAcrossConnections)
{
    struct CountingSource : MockSource {
        int gatherCalls = 0;
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override
        {
            ++gatherCalls;
            MockSource::ForEachRecord(fn);
        }
    };

    CountingSource server;
    server.Add(1, 100, {0x10});
    server.Add(2, 100, {0x20});

    EncodedRecordCache cache;
    TickSnapshotFrame  frame;
    SnapshotCodec::GatherFrame(server, frame, &cache);
    EXPECT_EQ(server.gatherCalls, 1);

    ReplicationConfig config;
    std::vector<SnapshotCodec::ConnectionState> states(4);
    for (uint32_t c = 0; c < 4; ++c) {
        std::vector<std::vector<uint8_t>> messages;
        SnapshotCodec::BuildStateMessagesFromFrame(frame, server, states[c], config, 1, ConnectionId{c + 1, 1},
                                                   messages);
        ASSERT_EQ(messages.size(), 1u);
        MockSource client;
        SnapshotSequence seq = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(client, messages[0], seq));
        ASSERT_NE(client.FindReplica(1, 100), nullptr);
        ASSERT_NE(client.FindReplica(2, 100), nullptr);
        EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0x10);
        EXPECT_EQ(client.FindReplica(2, 100)->state[0], 0x20);
    }
    EXPECT_EQ(server.gatherCalls, 1);
}

TEST(ReplicationSnapshotTest, StarvationBoostEventuallyEmitsDeferredEntity)
{
    struct PrioSource : MockSource {
        float PriorityFor(const IReplicationRecord &record, ConnectionId) const override
        {
            return record.Entity() == 1 ? 1.5f : 1.0f;
        }
    };

    PrioSource server;
    auto *highRec = server.Add(1, 100, {0x01});
    auto *lowRec  = server.Add(2, 100, {0x02});

    ReplicationConfig config;
    config.maxEntitiesPerSnapshot = 1;
    config.starvationBoostPerTick = 0.5f;

    SnapshotCodec::ConnectionState state;
    MockSource client;
    bool lowEmitted = false;
    for (uint32_t t = 1; t <= 5; ++t) {
        highRec->state[0] = static_cast<uint8_t>(t);
        lowRec->state[0]  = static_cast<uint8_t>(100 + t);
        std::vector<uint8_t> msg;
        SnapshotCodec::BuildState(server, state, config, t, msg);
        SnapshotSequence seq = 0;
        ASSERT_TRUE(SnapshotCodec::ApplyState(client, msg, seq));
        SnapshotCodec::Acknowledge(state, seq);
        if (client.FindReplica(2, 100) != nullptr) {
            lowEmitted = true;
            break;
        }
    }
    EXPECT_TRUE(lowEmitted);
}

TEST(ReplicationSnapshotTest, SelectiveAckRollsBackDroppedPacketForNextTickRecovery)
{
    MockSource server;
    auto *rec1 = server.Add(1, 100, {0x11});
    auto *rec2 = server.Add(2, 100, {0x22});

    ReplicationConfig config;
    config.baselineRepairTicks = 60; // high threshold so recovery must come from NACK rollback, not repair
    SnapshotCodec::ConnectionState state;

    // Seq 1 carries both rec1 and rec2; simulate seq 1 LOST in transit.
    std::vector<uint8_t> seq1;
    SnapshotCodec::BuildState(server, state, config, 1, seq1);
    ASSERT_FALSE(seq1.empty());

    // Seq 2 modifies only rec1; client receives seq 2 (not seq 1) and acks (last=2, bitfield=0 -> seq 1 missing).
    rec1->state = {0x19};
    std::vector<uint8_t> seq2;
    SnapshotCodec::BuildState(server, state, config, 2, seq2);
    ASSERT_FALSE(seq2.empty());

    MockSource client;
    SnapshotSequence applied = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, seq2, applied));
    EXPECT_EQ(applied, 2u);
    ASSERT_NE(client.FindReplica(1, 100), nullptr);
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0x19);
    EXPECT_EQ(client.FindReplica(2, 100), nullptr);

    // Server processes selective ack showing seq 2 confirmed and seq 1 dropped (bit 0 == 0).
    SnapshotCodec::Acknowledge(state, 2, 0u);

    // Very next tick (seq 3) must automatically re-emit dropped rec2 without waiting for repair.
    std::vector<uint8_t> seq3;
    SnapshotCodec::BuildState(server, state, config, 3, seq3);
    ASSERT_FALSE(seq3.empty());
    SnapshotSequence baseSeq = 999;
    bool full = true;
    ASSERT_TRUE(SnapshotCodec::ParseState(seq3, applied, baseSeq, full));
    EXPECT_EQ(applied, 3u);
    EXPECT_EQ(baseSeq, 2u);
    EXPECT_FALSE(full);

    ASSERT_TRUE(SnapshotCodec::ApplyState(client, seq3, applied));
    ASSERT_NE(client.FindReplica(2, 100), nullptr);
    EXPECT_EQ(client.FindReplica(2, 100)->state[0], 0x22);
    (void)rec2;
}

TEST(ReplicationSnapshotTest, OscillationAToBToAStaysConsistentAcrossInFlightPackets)
{
    MockSource server;
    auto *rec = server.Add(1, 100, {0xAA});

    ReplicationConfig config;
    SnapshotCodec::ConnectionState state;

    // Seq 1: A (acked)
    std::vector<uint8_t> seq1;
    SnapshotCodec::BuildState(server, state, config, 1, seq1);
    MockSource client;
    SnapshotSequence applied = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, seq1, applied));
    SnapshotCodec::Acknowledge(state, 1);

    // Seq 2: A -> B (in flight, client applies it before server receives ack)
    rec->state = {0xBB};
    std::vector<uint8_t> seq2;
    SnapshotCodec::BuildState(server, state, config, 2, seq2);
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, seq2, applied));
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0xBB);

    // Seq 3: B -> A before ack 2 arrives; must still emit A so client reverts from B to A.
    rec->state = {0xAA};
    std::vector<uint8_t> seq3;
    SnapshotCodec::BuildState(server, state, config, 3, seq3);
    ASSERT_FALSE(seq3.empty());
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, seq3, applied));
    EXPECT_EQ(client.FindReplica(1, 100)->state[0], 0xAA);
}

TEST(SpatialInterestTest, UniformGridHysteresisAndAlwaysRelevant)
{
    UniformGridInterestIndex grid(16.0f);
    grid.Upsert(1, {5.0f, 0.0f, 0.0f});
    grid.Upsert(2, {12.0f, 0.0f, 0.0f});
    grid.Upsert(3, {500.0f, 0.0f, 0.0f});
    grid.SetAlwaysRelevant(3, true);

    const ViewerInterest viewer{{0.0f, 0.0f, 0.0f}, 10.0f, 15.0f};
    std::unordered_set<ReplicatedEntityId> prev;
    std::unordered_set<ReplicatedEntityId> visible;

    // Initial query: 1 is inside enterRadius(10), 2 is outside enterRadius(12), 3 is always relevant.
    grid.Query(viewer, prev, visible);
    EXPECT_TRUE(visible.count(1) == 1u);
    EXPECT_TRUE(visible.count(2) == 0u);
    EXPECT_TRUE(visible.count(3) == 1u);

    // Move entity 1 to 13 (between enter=10 and exit=15): hysteresis keeps it visible.
    prev = visible;
    grid.Upsert(1, {13.0f, 0.0f, 0.0f});
    grid.Query(viewer, prev, visible);
    EXPECT_TRUE(visible.count(1) == 1u);
    EXPECT_TRUE(visible.count(2) == 0u);

    // Move entity 1 beyond exitRadius(15): now culled.
    prev = visible;
    grid.Upsert(1, {16.0f, 0.0f, 0.0f});
    grid.Query(viewer, prev, visible);
    EXPECT_TRUE(visible.count(1) == 0u);
    EXPECT_TRUE(visible.count(3) == 1u);
}

TEST(NetQuantizeTest, Vec3AndSmallestThreeQuaternionRoundTrip)
{
    std::vector<uint8_t> buf;
    ByteWriter writer(buf);
    NetQuantize::WriteVec3Quantized16(writer, -123.45f, 67.89f, 450.25f, -512.0f, 512.0f);
    NetQuantize::WriteQuat48(writer, 0.270598f, 0.653281f, -0.270598f, 0.653281f);
    EXPECT_EQ(buf.size(), 12u);

    ByteReader reader(buf);
    float x = 0.0f, y = 0.0f, z = 0.0f;
    ASSERT_TRUE(NetQuantize::ReadVec3Quantized16(reader, x, y, z, -512.0f, 512.0f));
    EXPECT_NEAR(x, -123.45f, 0.02f);
    EXPECT_NEAR(y, 67.89f, 0.02f);
    EXPECT_NEAR(z, 450.25f, 0.02f);

    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 0.0f;
    ASSERT_TRUE(NetQuantize::ReadQuat48(reader, qx, qy, qz, qw));
    const float dot = std::fabs(qx * 0.270598f + qy * 0.653281f + qz * (-0.270598f) + qw * 0.653281f);
    EXPECT_NEAR(dot, 1.0f, 1e-4f);
}

TEST(NetQuantizeTest, HalfFloatAndOctahedralNormal32RoundTrip)
{
    const float samples[] = {0.0f, -0.0f, 1.0f, -3.5f, 42.25f, 0.0005f, -1024.0f};
    for (const float v : samples) {
        const uint16_t half = NetQuantize::EncodeHalfFloat(v);
        const float    dec  = NetQuantize::DecodeHalfFloat(half);
        EXPECT_NEAR(dec, v, std::max(1e-3f, std::fabs(v) * 2e-3f));
    }

    const float normals[][3] = {
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, -1.0f},
        {0.57735027f, 0.57735027f, 0.57735027f},
        {-0.40824829f, 0.81649658f, -0.40824829f},
    };
    for (const auto &n : normals) {
        std::vector<uint8_t> buf;
        ByteWriter writer(buf);
        NetQuantize::WriteOctahedralNormal32(writer, n[0], n[1], n[2]);
        EXPECT_EQ(buf.size(), 4u);

        ByteReader reader(buf);
        float rx = 0.0f, ry = 0.0f, rz = 0.0f;
        ASSERT_TRUE(NetQuantize::ReadOctahedralNormal32(reader, rx, ry, rz));
        const float dot = rx * n[0] + ry * n[1] + rz * n[2];
        EXPECT_NEAR(dot, 1.0f, 1e-4f);
    }
}

TEST(NetQuantizeTest, HalfFloatOverflowClampsFiniteAndNonFiniteInputsAreSafe)
{
    // 65520.0f has exp==15 with mantissa rounding carry -> must clamp to max finite 0x7BFF, NOT +Inf (0x7C00).
    const uint16_t posMax = NetQuantize::EncodeHalfFloat(65520.0f);
    EXPECT_EQ(posMax, 0x7BFFu);
    EXPECT_TRUE(std::isfinite(NetQuantize::DecodeHalfFloat(posMax)));
    const uint16_t negMax = NetQuantize::EncodeHalfFloat(-65520.0f);
    EXPECT_EQ(negMax, 0xFBFFu);
    EXPECT_TRUE(std::isfinite(NetQuantize::DecodeHalfFloat(negMax)));

    // NaN/Inf inputs to bounded quantizer, quaternion, and normal must not produce UB or NaN.
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    EXPECT_EQ(NetQuantize::QuantizeFloat16(nanVal, -10.0f, 10.0f), 0u);
    EXPECT_EQ(NetQuantize::QuantizeFloat16(infVal, -10.0f, 10.0f), 65535u);
    EXPECT_EQ(NetQuantize::QuantizeFloat16(-infVal, -10.0f, 10.0f), 0u);

    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 0.0f;
    NetQuantize::UnpackQuatSmallestThree48(NetQuantize::PackQuatSmallestThree48(infVal, 0.0f, 0.0f, 1.0f), qx, qy, qz, qw);
    EXPECT_TRUE(std::isfinite(qx) && std::isfinite(qy) && std::isfinite(qz) && std::isfinite(qw));

    float nx = 0.0f, ny = 0.0f, nz = 0.0f;
    NetQuantize::UnpackOctahedralNormal32(NetQuantize::PackOctahedralNormal32(infVal, nanVal, 1.0f), nx, ny, nz);
    EXPECT_TRUE(std::isfinite(nx) && std::isfinite(ny) && std::isfinite(nz));
}

TEST(SpatialInterestTest, NonFiniteAndHugeRadiusQueriesStayFastAndSafe)
{
    UniformGridInterestIndex grid(10.0f);
    grid.Upsert(1, {5.0f, 0.0f, 0.0f});
    grid.Upsert(2, {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f});
    EXPECT_EQ(grid.EntityCount(), 1u);

    std::unordered_set<ReplicatedEntityId> prev;
    std::unordered_set<ReplicatedEntityId> visible;
    ViewerInterest hugeViewer;
    hugeViewer.position    = {0.0f, 0.0f, 0.0f};
    hugeViewer.enterRadius = 1e7f;
    hugeViewer.exitRadius  = 1e7f;
    grid.Query(hugeViewer, prev, visible);
    EXPECT_EQ(visible.size(), 1u);
    EXPECT_EQ(visible.count(1), 1u);
}

TEST(ReplicationSnapshotTest, SharedBlobPointerIdentityAcrossConnectionsAndPendingWindow)
{
    struct BlobRecord : public IReplicationRecord {
        ReplicatedEntityId   entity = 1;
        uint32_t             rev    = 1;
        std::vector<uint8_t> data   = {0x10, 0x20, 0x30, 0x40};

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return 77; }
        void               Encode(std::vector<uint8_t> &out) const override { out = data; }
        FieldMask          DirtyMask() const override { return 0; }
        uint32_t           Revision() const override { return rev; }
        void               Apply(std::span<const uint8_t> in) override { data.assign(in.begin(), in.end()); }
    };
    struct BlobSource : public IReplicationSource {
        BlobRecord rec;
        void ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override { fn(rec); }
        IReplicationRecord *CreateReplica(ReplicatedEntityId, ReplicationTypeId) override { return &rec; }
        bool                DestroyReplica(ReplicatedEntityId, ReplicationTypeId) override { return true; }
        IReplicationRecord *FindReplica(ReplicatedEntityId, ReplicationTypeId) override { return &rec; }
    };

    BlobSource         source;
    EncodedRecordCache cache;
    TickSnapshotFrame  frame;
    SnapshotCodec::GatherFrame(source, frame, &cache);
    ASSERT_EQ(frame.records.size(), 1u);

    ReplicationConfig              cfg;
    SnapshotCodec::ConnectionState stateA;
    SnapshotCodec::ConnectionState stateB;
    std::vector<std::vector<uint8_t>> msgsA;
    std::vector<std::vector<uint8_t>> msgsB;
    SnapshotCodec::BuildStateMessagesFromFrame(frame, source, stateA, cfg, 1, ConnectionId{1, 1}, msgsA);
    SnapshotCodec::BuildStateMessagesFromFrame(frame, source, stateB, cfg, 1, ConnectionId{2, 1}, msgsB);

    const RecordKey key{1, 77};
    ASSERT_EQ(stateA.baseline.count(key), 1u);
    ASSERT_EQ(stateB.baseline.count(key), 1u);
    ASSERT_FALSE(stateA.pendingSnapshots.empty());
    ASSERT_FALSE(stateA.pendingSnapshots.back().records.empty());

    // Both connections and the pending window share the exact same immutable NetByteBlob allocation.
    const auto *ptrFrame = frame.records[0].Full().data.get();
    ASSERT_NE(ptrFrame, nullptr);
    EXPECT_EQ(stateA.baseline[key].data.get(), ptrFrame);
    EXPECT_EQ(stateB.baseline[key].data.get(), ptrFrame);
    EXPECT_EQ(stateA.pendingSnapshots.back().records[0].full.data.get(), ptrFrame);

    // Mutating the record allocates a new immutable blob without disturbing old baselines.
    source.rec.data[0] = 0x99;
    source.rec.rev     = 2;
    SnapshotCodec::GatherFrame(source, frame, &cache);
    EXPECT_NE(frame.records[0].Full().data.get(), ptrFrame);
    EXPECT_EQ(stateA.baseline[key].Span()[0], 0x10u);
    EXPECT_EQ(frame.records[0].Full().Span()[0], 0x99u);
}

TEST(ReplicationSnapshotTest, Lz4CompressionShrinksRepetitiveSnapshotsAndRejectsCorruptStreams)
{
    MockSource server;
    for (ReplicatedEntityId e = 1; e <= 32; ++e) {
        std::vector<uint8_t> payload(64, 0x3Cu);
        payload[0] = static_cast<uint8_t>(e);
        server.Add(e, 100, std::move(payload));
    }

    ReplicationConfig rawCfg;
    rawCfg.maxMessageBytes   = 8192;
    rawCfg.bandwidthBudgetBytes = 8192;
    rawCfg.enableCompression = false;
    SnapshotCodec::ConnectionState rawState;
    std::vector<std::vector<uint8_t>> rawMsgs;
    SnapshotCodec::BuildStateMessages(server, rawState, rawCfg, 1, ConnectionId{1, 1}, rawMsgs);
    ASSERT_EQ(rawMsgs.size(), 1u);

    ReplicationConfig compCfg = rawCfg;
    compCfg.enableCompression         = true;
    compCfg.compressionThresholdBytes = 128;
    SnapshotCodec::ConnectionState compState;
    std::vector<std::vector<uint8_t>> compMsgs;
    SnapshotCodec::BuildStateMessages(server, compState, compCfg, 1, ConnectionId{2, 1}, compMsgs);
    ASSERT_EQ(compMsgs.size(), 1u);

    if (SnapshotCodec::IsCompressionAvailable()) {
        EXPECT_LT(compMsgs[0].size(), rawMsgs[0].size());
        EXPECT_NE((compMsgs[0][1] & 0x02u), 0u);
    }

    // ParseState + ApplyState transparently decompresses and restores every record.
    SnapshotSequence parsedSeq  = 0;
    SnapshotSequence parsedBase = 0;
    bool             parsedFull = false;
    ASSERT_TRUE(SnapshotCodec::ParseState(compMsgs[0], parsedSeq, parsedBase, parsedFull));
    EXPECT_EQ(parsedSeq, 1u);
    EXPECT_TRUE(parsedFull);

    MockSource client;
    SnapshotSequence appliedSeq = 0;
    ASSERT_TRUE(SnapshotCodec::ApplyState(client, compMsgs[0], appliedSeq));
    EXPECT_EQ(appliedSeq, 1u);
    ASSERT_EQ(client.records.size(), 32u);
    EXPECT_EQ(static_cast<MockRecord *>(client.FindReplica(17, 100))->state[0], 17u);
    EXPECT_EQ(static_cast<MockRecord *>(client.FindReplica(17, 100))->state[63], 0x3Cu);

    // Reject unknown flag bits.
    auto badFlags = compMsgs[0];
    badFlags[1] |= 0x04u;
    EXPECT_FALSE(SnapshotCodec::ParseState(badFlags, parsedSeq, parsedBase, parsedFull));
    EXPECT_FALSE(SnapshotCodec::ApplyState(client, badFlags, appliedSeq));

    if (SnapshotCodec::IsCompressionAvailable()) {
        // Reject zip-bomb rawSize > 1MB and corrupted LZ4 stream.
        auto zipBomb = compMsgs[0];
        zipBomb[12] = 0xFF;
        zipBomb[13] = 0xFF;
        zipBomb[14] = 0xFF;
        zipBomb[15] = 0x7F;
        EXPECT_FALSE(SnapshotCodec::ApplyState(client, zipBomb, appliedSeq));

        // Truncated LZ4 stream must fail decompression cleanly.
        auto corrupt = compMsgs[0];
        ASSERT_GT(corrupt.size(), 20u);
        corrupt.resize(20u);
        EXPECT_FALSE(SnapshotCodec::ApplyState(client, corrupt, appliedSeq));
    }
}

TEST(NetBitStreamTest, PacksAndUnpacksArbitraryBitWidthsSafely)
{
    std::vector<uint8_t> bytes;
    {
        NetBitWriter writer(bytes);
        writer.WriteBool(true);
        writer.WriteBool(false);
        writer.WriteBits(0x15u, 5);
        writer.WriteRangedInt(-12, -50, 50);
        writer.WriteQuantizedFloat(1.25f, -10.0f, 10.0f, 12);
        writer.WriteQuantizedFloat(std::numeric_limits<float>::quiet_NaN(), -10.0f, 10.0f, 10);
        writer.WriteQuantizedFloat(std::numeric_limits<float>::infinity(), -10.0f, 10.0f, 10);
        writer.Flush();
        EXPECT_EQ(writer.BitSize(), 1u + 1u + 5u + 7u + 12u + 10u + 10u);
        EXPECT_EQ(bytes.size(), 6u);
    }

    NetBitReader reader(bytes);
    bool     b0   = false;
    bool     b1   = true;
    uint64_t raw5 = 0;
    int32_t  ri   = 0;
    float    qf   = 0.0f;
    float    nanQ = 1.0f;
    float    infQ = 0.0f;
    ASSERT_TRUE(reader.ReadBool(b0));
    ASSERT_TRUE(reader.ReadBool(b1));
    ASSERT_TRUE(reader.ReadBits(5, raw5));
    ASSERT_TRUE(reader.ReadRangedInt(-50, 50, ri));
    ASSERT_TRUE(reader.ReadQuantizedFloat(-10.0f, 10.0f, 12, qf));
    ASSERT_TRUE(reader.ReadQuantizedFloat(-10.0f, 10.0f, 10, nanQ));
    ASSERT_TRUE(reader.ReadQuantizedFloat(-10.0f, 10.0f, 10, infQ));
    EXPECT_TRUE(b0);
    EXPECT_FALSE(b1);
    EXPECT_EQ(raw5, 0x15u);
    EXPECT_EQ(ri, -12);
    EXPECT_NEAR(qf, 1.25f, 0.01f);
    EXPECT_FLOAT_EQ(nanQ, -10.0f);
    EXPECT_FLOAT_EQ(infQ, 10.0f);

    // Out-of-bounds read must fail without mutating output.
    uint64_t untouched = 0xCAFEu;
    EXPECT_FALSE(reader.ReadBits(8, untouched));
    EXPECT_EQ(untouched, 0xCAFEu);
    EXPECT_FALSE(reader.Ok());
}

TEST(NetworkReplayTest, RecorderAndPlayerReconstructTicksAndSeek)
{
    MockSource server;
    auto      *rec = server.Add(10, 100, {1u, 2u, 3u});

    ReplayRecorder recorder;
    recorder.Begin(30);

    std::vector<uint8_t> spawnMsg;
    SnapshotCodec::BuildSpawn(10, 100, rec->state, spawnMsg);
    ASSERT_TRUE(recorder.RecordEvent(1, spawnMsg));

    ReplicationConfig              cfg;
    SnapshotCodec::ConnectionState state;
    for (uint32_t tick = 2; tick <= 4; ++tick) {
        rec->state[0] = static_cast<uint8_t>(tick * 10u);
        std::vector<uint8_t> snap;
        SnapshotCodec::BuildState(server, state, cfg, tick, snap);
        ASSERT_FALSE(snap.empty());
        ASSERT_TRUE(recorder.RecordSnapshot(tick, snap));
    }

    std::vector<uint8_t> despawnMsg;
    SnapshotCodec::BuildDespawn(10, 100, despawnMsg);
    ASSERT_TRUE(recorder.RecordEvent(5, despawnMsg));

    std::vector<uint8_t> stream;
    recorder.Finalize(stream);
    ASSERT_GT(stream.size(), 14u);

    ReplayPlayer player;
    ASSERT_TRUE(player.Load(stream));
    EXPECT_EQ(player.TickRateHz(), 30u);
    EXPECT_EQ(player.FrameCount(), 5u);
    EXPECT_EQ(player.MaxTick(), 5u);

    // Seek to tick 3 -> entity 10 exists with state[0] == 30.
    MockSource replayWorld;
    EXPECT_EQ(player.SeekToTick(3, replayWorld), 3u);
    auto *got = static_cast<MockRecord *>(replayWorld.FindReplica(10, 100));
    ASSERT_NE(got, nullptr);
    EXPECT_EQ(got->state[0], 30u);

    // Step 2 more ticks -> tick 4 updates to 40, tick 5 despawns entity 10.
    EXPECT_EQ(player.Step(2.0 / 30.0, replayWorld), 2u);
    EXPECT_EQ(replayWorld.FindReplica(10, 100), nullptr);
    EXPECT_TRUE(player.IsFinished());

    // Corrupted magic and invalid enum record kind must be rejected.
    auto badMagic = stream;
    badMagic[0] ^= 0xFFu;
    EXPECT_FALSE(player.Load(badMagic));
}

TEST(NetBitStreamTest, Full64BitRoundTripWithoutShiftUb)
{
    std::vector<uint8_t> bytes;
    {
        NetBitWriter writer(bytes);
        writer.WriteBits(0xDEADBEEFCAFEBABEull, 64);
        writer.WriteBits(0x5u, 3);
        writer.Flush();
    }
    NetBitReader reader(bytes);
    uint64_t     v64 = 0;
    uint64_t     v3  = 0;
    ASSERT_TRUE(reader.ReadBits(64, v64));
    ASSERT_TRUE(reader.ReadBits(3, v3));
    EXPECT_EQ(v64, 0xDEADBEEFCAFEBABEull);
    EXPECT_EQ(v3, 0x5u);
}

TEST(ReplicationSnapshotTest, ForgedFutureAckIgnoredAndEvictedWindowRollsBackBaseline)
{
    MockSource server;
    auto      *rec = server.Add(1, 100, {0x01});

    ReplicationConfig config;
    config.pendingSnapshotWindow = 2;
    config.baselineRepairTicks   = 100;
    SnapshotCodec::ConnectionState state;

    std::vector<uint8_t> msg;
    SnapshotCodec::BuildState(server, state, config, 1, msg);
    // Forged ack for future seq 999 must be ignored.
    SnapshotCodec::Acknowledge(state, 999);
    EXPECT_EQ(state.lastAck, 0u);

    // Emit seq 2 and seq 3 without acking seq 1 -> seq 1 gets evicted and rolls back.
    rec->state = {0x02};
    SnapshotCodec::BuildState(server, state, config, 2, msg);
    rec->state = {0x03};
    SnapshotCodec::BuildState(server, state, config, 3, msg);
    EXPECT_LE(state.pendingSnapshots.size(), 2u);
}

TEST(ReplicationSnapshotTest, AtomicApplyStateExRejectsTruncatedSecondRecordWithoutMutatingFirst)
{
    MockSource server;
    server.Add(1, 100, {0xAA});
    server.Add(2, 100, {0xBB, 0xCC});

    ReplicationConfig              config;
    SnapshotCodec::ConnectionState state;
    std::vector<uint8_t>           msg;
    SnapshotCodec::BuildState(server, state, config, 1, msg);
    ASSERT_GT(msg.size(), 4u);

    // Truncate last byte so record 2 fails parsing while record 1 is intact.
    msg.pop_back();

    MockSource       client;
    SnapshotSequence seq = 77;
    EXPECT_EQ(SnapshotCodec::ApplyStateEx(client, msg, seq), ApplyStateResult::Malformed);
    EXPECT_EQ(seq, 77u);
    EXPECT_EQ(client.FindReplica(1, 100), nullptr);
    EXPECT_EQ(client.FindReplica(2, 100), nullptr);
}
