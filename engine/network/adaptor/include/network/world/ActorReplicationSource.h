//
// Created on 2026/10/03.
//

#pragma once

#include <framework/serialization/SerializationContext.h>
#include <framework/world/World.h>
#include <network/replication/IReplicationSource.h>

#include <deque>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::net {

    class ISpatialInterestIndex;

    // Cross-DLL thread-aware guard set while applying replicated state so mutators can skip gameplay side effects.
    bool IsApplyingReplication();

    class ReplicationApplyScope {
    public:
        ReplicationApplyScope();
        ~ReplicationApplyScope();
        ReplicationApplyScope(const ReplicationApplyScope &)            = delete;
        ReplicationApplyScope &operator=(const ReplicationApplyScope &) = delete;
    };

    enum class FieldQuantizeKind : uint8_t {
        None = 0,
        BoundedFloat16,
        HalfFloat16,
        BoundedVec3_16,
        OctahedralNormal32,
        QuatSmallestThree48,
        Count
    };

    struct QuantizedFieldSpec {
        std::string       fieldName;
        FieldQuantizeKind kind     = FieldQuantizeKind::None;
        float             minBound = -1024.0f;
        float             maxBound = 1024.0f;
    };

    struct ReplicatedMember {
        std::string              name;
        const TypeInfoRT        *info               = nullptr;
        serialize::SetterFn      setter             = nullptr;
        serialize::GetterConstFn getter             = nullptr;
        bool                     fromPersistentData = false;
        ReplicationCondition     condition          = ReplicationCondition::Always;
        QuantizedFieldSpec       quantize;
    };

    using OnRepCallback = std::function<void(ReplicatedEntityId entity, const Uuid &componentTypeId,
                                             std::string_view fieldName)>;
    using ConnectionSessionResolver = std::function<SessionId(ConnectionId)>;

    struct ActorReplicationType {
        Uuid                          componentTypeId;
        ReplicationTypeId             type      = 0;
        bool                          isDynamic = false;
        std::vector<ReplicatedMember> members;
        std::vector<ComponentBase *>  bucket;
    };

    // Record view returned through IReplicationSource; copies state to stack before firing OnRep to stay reentrancy-safe.
    class ActorReplicationRecord : public IReplicationRecord {
    public:
        const ActorReplicationType *type      = nullptr;
        ComponentBase              *component = nullptr;
        ReplicatedEntityId          entity    = 0;
        uint32_t                    revision  = 0;
        const OnRepCallback        *onRep     = nullptr;

        ReplicatedEntityId Entity() const override { return entity; }
        ReplicationTypeId  Type() const override { return type != nullptr ? type->type : 0; }

        void      Encode(std::vector<uint8_t> &out) const override;
        FieldMask DirtyMask() const override;
        uint32_t  Revision() const override;
        void      Apply(std::span<const uint8_t> data) override;
        bool      TryApply(std::span<const uint8_t> data) override;

        uint32_t FieldCount() const override;
        void     EncodeField(uint32_t index, std::vector<uint8_t> &out) const override;
        void     ApplyField(uint32_t index, std::span<const uint8_t> data) override;
        bool     TryApplyField(uint32_t index, std::span<const uint8_t> data) override;

    private:
        mutable std::vector<uint8_t> fieldScratch;
    };

    // Reflection-driven replication source over World Actors/Components with O(1) lookup and World::Reset safety.
    class ActorReplicationSource : public IReplicationSource, public IWorldEvent {
    public:
        explicit ActorReplicationSource(World &world);
        ~ActorReplicationSource() override;

        void RegisterComponent(const Uuid &componentTypeId, ReplicationTypeId replicationTypeId);
        void RegisterDynamicComponent(ReplicationTypeId replicationTypeId);
        bool SetFieldQuantization(ReplicationTypeId replicationTypeId, const QuantizedFieldSpec &spec);
        bool SetFieldCondition(ReplicationTypeId replicationTypeId, std::string_view fieldName,
                               ReplicationCondition condition);

        void SetOnRepCallback(OnRepCallback cb) { onRepCallback = std::move(cb); }
        void SetConnectionSessionResolver(ConnectionSessionResolver resolver) { sessionResolver = std::move(resolver); }

        void     EnableRevisionTracking(bool enabled);
        void     MarkDirty(const Uuid &actorUuid);
        uint32_t GetRevision(const Uuid &actorUuid) const;

        void SetSpatialIndex(ISpatialInterestIndex *index) { spatialIndex = index; }
        void SyncSpatialPositions();

        // Clears cached Actor* references safely on World::Reset().
        void ClearActors();

        bool CaptureActorState(const Uuid &actorUuid, std::vector<uint8_t> &out) const;
        bool RestoreActorState(const Uuid &actorUuid, std::span<const uint8_t> data);

        void                ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override;
        FieldMask           AllowedFieldsFor(const IReplicationRecord &record, ConnectionId connection,
                                             bool isInitialSync) const override;
        IReplicationRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;
        bool                DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;
        IReplicationRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;

        void OnActorAttached(Actor *actor) override;
        void OnActorDetached(Actor *actor) override;

        static ReplicatedEntityId EntityIdFor(const Uuid &id);

    private:
        const ActorReplicationType *FindType(ReplicationTypeId type) const;
        ActorReplicationType       *FindType(ReplicationTypeId type);
        Actor                      *FindActor(ReplicatedEntityId entity) const;
        void                        InsertSortedActor(Actor *actor);
        void                        RemoveSortedActor(Actor *actor);

        World                                          &world;
        std::unordered_map<ReplicatedEntityId, Actor *> actorIndex;
        std::vector<Actor *>                            sortedActors;
        std::unordered_map<ReplicatedEntityId, uint32_t> actorRevisions;
        bool                                            revisionTracking = false;
        ISpatialInterestIndex                          *spatialIndex     = nullptr;
        OnRepCallback                                   onRepCallback;
        ConnectionSessionResolver                       sessionResolver;
        std::deque<ActorReplicationType>                types;
        std::unordered_map<ReplicationTypeId, size_t>   typeIndex;
        std::unordered_map<Uuid, size_t>                componentTypeLookup;
        ActorReplicationRecord                          scratch;
    };

} // namespace sky::net
