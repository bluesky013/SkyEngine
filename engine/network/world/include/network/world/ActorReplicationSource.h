//
// Created on 2026/10/03.
//

#pragma once

#include <network/replication/IReplicationSource.h>
#include <network/replication/SpatialInterest.h>

#include <framework/serialization/SerializationContext.h>
#include <framework/world/World.h>

#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::net {

    // Set while the replication source applies state, so component mutators can skip gameplay
    // side effects (for example reconstructing backend objects) during a replicated apply.
    bool IsApplyingReplication();

    class ReplicationApplyScope {
    public:
        ReplicationApplyScope();
        ~ReplicationApplyScope();
        ReplicationApplyScope(const ReplicationApplyScope &)            = delete;
        ReplicationApplyScope &operator=(const ReplicationApplyScope &) = delete;

    private:
        bool previous;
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

    // One reflected member selected for replication.
    struct ReplicatedMember {
        std::string              name;
        const TypeInfoRT        *info               = nullptr;
        serialize::SetterFn      setter             = nullptr;
        serialize::GetterConstFn getter             = nullptr;
        bool                     fromPersistentData = false;
        QuantizedFieldSpec       quantize;
    };

    using OnRepCallback = std::function<void(ReplicatedEntityId entity, const Uuid &componentTypeId,
                                             std::string_view fieldName)>;

    // A component type and its replicated members (from REPLICATED reflection flags).
    struct ActorReplicationType {
        Uuid                          componentTypeId;
        ReplicationTypeId             type      = 0;
        bool                          isDynamic = false;
        std::vector<ReplicatedMember> members;

        // Per-iteration bucket of live components of this type (dense, deterministic order).
        std::vector<ComponentBase *> bucket;
    };

    // Record returned through the seam; reused per iteration/call.
    class ActorReplicationRecord : public IReplicationRecord {
    public:
        const ActorReplicationType *type      = nullptr;
        ComponentBase              *component = nullptr;
        ReplicatedEntityId          entity    = 0;
        uint32_t                    revision  = 0;
        const OnRepCallback        *onRep     = nullptr;

        ReplicatedEntityId Entity() const override
        {
            return entity;
        }
        ReplicationTypeId Type() const override
        {
            return type != nullptr ? type->type : 0;
        }

        void      Encode(std::vector<uint8_t> &out) const override;
        FieldMask DirtyMask() const override;
        uint32_t  Revision() const override;
        void      Apply(std::span<const uint8_t> data) override;

        uint32_t FieldCount() const override;
        void     EncodeField(uint32_t index, std::vector<uint8_t> &out) const override;
        void     ApplyField(uint32_t index, std::span<const uint8_t> data) override;

    private:
        mutable std::vector<uint8_t> fieldScratch;
    };

    // Reflection-driven replication source over World Actors/Components with O(1) entity lookup.
    class ActorReplicationSource : public IReplicationSource, public IWorldEvent {
    public:
        explicit ActorReplicationSource(World &world);
        ~ActorReplicationSource() override;

        void RegisterComponent(const Uuid &componentTypeId, ReplicationTypeId replicationTypeId);
        // Registers DynamicReplicatedComponent for field-level dynamic property-bag delta replication.
        void RegisterDynamicComponent(ReplicationTypeId replicationTypeId);
        // Configures compact quantized serialization for a specific reflected replicated field.
        bool SetFieldQuantization(ReplicationTypeId replicationTypeId, const QuantizedFieldSpec &spec);

        // Fires inside ReplicationApplyScope whenever a replicated field or dynamic slot is applied on a client.
        void SetOnRepCallback(OnRepCallback cb) { onRepCallback = std::move(cb); }

        // Enables monotonic revision tracking so unchanged components skip reflection encoding.
        void     EnableRevisionTracking(bool enabled);
        void     MarkDirty(const Uuid &actorUuid);
        uint32_t GetRevision(const Uuid &actorUuid) const;

        // Updates an attached spatial interest index from TransformComponent world translations.
        void SetSpatialIndex(ISpatialInterestIndex *index) { spatialIndex = index; }
        void SyncSpatialPositions();

        // Captures/restores all registered replicated components of one Actor for seamless zone handover.
        bool CaptureActorState(const Uuid &actorUuid, std::vector<uint8_t> &out) const;
        bool RestoreActorState(const Uuid &actorUuid, std::span<const uint8_t> data);

        void                ForEachRecord(const std::function<void(IReplicationRecord &)> &fn) override;
        IReplicationRecord *CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;
        bool                DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;
        IReplicationRecord *FindReplica(ReplicatedEntityId entity, ReplicationTypeId type) override;

        // IWorldEvent: keep the entity index in sync with the world.
        void OnActorAttached(Actor *actor) override;
        void OnActorDetached(Actor *actor) override;

        // Deterministic 64-bit identity for an actor's uuid; the host uses the same mapping.
        static ReplicatedEntityId EntityIdFor(const Uuid &id);

    private:
        ActorReplicationType *FindType(ReplicationTypeId type);
        Actor                *FindActor(ReplicatedEntityId entity) const;
        void                  InsertSortedActor(Actor *actor);
        void                  RemoveSortedActor(Actor *actor);

        World                                          &world;
        std::unordered_map<ReplicatedEntityId, Actor *> actorIndex;
        std::vector<Actor *>                            sortedActors;
        std::unordered_map<ReplicatedEntityId, uint32_t> actorRevisions;
        bool                                            revisionTracking = false;
        ISpatialInterestIndex                          *spatialIndex     = nullptr;
        OnRepCallback                                   onRepCallback;
        std::vector<ActorReplicationType>               types;
        std::unordered_map<ReplicationTypeId, size_t>   typeIndex;
        std::unordered_map<Uuid, size_t>                componentTypeLookup;
        ActorReplicationRecord                          scratch;
    };

} // namespace sky::net
