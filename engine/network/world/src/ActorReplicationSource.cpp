//
// Created on 2026/10/03.
//

#include <network/world/ActorReplicationSource.h>

#include <network/detail/ByteCodec.h>
#include <network/replication/NetQuantize.h>

#include <framework/serialization/BinaryArchive.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector3.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace sky::net {

    namespace {
        thread_local bool g_applyingReplication = false;

        bool IsQuantizeCompatible(const ReplicatedMember &member, const QuantizedFieldSpec &spec)
        {
            if (spec.kind == FieldQuantizeKind::None) {
                return true;
            }
            if (member.info == nullptr) {
                return false;
            }
            const Uuid &typeId = member.info->registeredId;
            if (spec.kind == FieldQuantizeKind::BoundedFloat16) {
                return typeId == TypeInfo<float>::RegisteredId() && std::isfinite(spec.minBound) &&
                       std::isfinite(spec.maxBound) && spec.minBound < spec.maxBound;
            }
            if (spec.kind == FieldQuantizeKind::HalfFloat16) {
                return typeId == TypeInfo<float>::RegisteredId();
            }
            if (spec.kind == FieldQuantizeKind::BoundedVec3_16) {
                return typeId == TypeInfo<Vector3>::RegisteredId() && std::isfinite(spec.minBound) &&
                       std::isfinite(spec.maxBound) && spec.minBound < spec.maxBound;
            }
            if (spec.kind == FieldQuantizeKind::OctahedralNormal32) {
                return typeId == TypeInfo<Vector3>::RegisteredId();
            }
            if (spec.kind == FieldQuantizeKind::QuatSmallestThree48) {
                return typeId == TypeInfo<Quaternion>::RegisteredId();
            }
            return false;
        }

        bool TryEncodeQuantized(const ReplicatedMember &member, const Any &value, std::vector<uint8_t> &payload)
        {
            const FieldQuantizeKind kind = member.quantize.kind;
            if (kind == FieldQuantizeKind::None || member.info == nullptr) {
                return false;
            }
            const Uuid &typeId = member.info->registeredId;
            payload.clear();
            ByteWriter writer(payload);
            if (kind == FieldQuantizeKind::BoundedFloat16 && typeId == TypeInfo<float>::RegisteredId()) {
                const float v = *static_cast<const float *>(value.Data());
                writer.U16(NetQuantize::QuantizeFloat16(v, member.quantize.minBound, member.quantize.maxBound));
                return true;
            }
            if (kind == FieldQuantizeKind::HalfFloat16 && typeId == TypeInfo<float>::RegisteredId()) {
                const float v = *static_cast<const float *>(value.Data());
                writer.U16(NetQuantize::EncodeHalfFloat(v));
                return true;
            }
            if (kind == FieldQuantizeKind::BoundedVec3_16 && typeId == TypeInfo<Vector3>::RegisteredId()) {
                const auto &v = *static_cast<const Vector3 *>(value.Data());
                NetQuantize::WriteVec3Quantized16(writer, v.x, v.y, v.z, member.quantize.minBound,
                                                  member.quantize.maxBound);
                return true;
            }
            if (kind == FieldQuantizeKind::OctahedralNormal32 && typeId == TypeInfo<Vector3>::RegisteredId()) {
                const auto &v = *static_cast<const Vector3 *>(value.Data());
                NetQuantize::WriteOctahedralNormal32(writer, v.x, v.y, v.z);
                return true;
            }
            if (kind == FieldQuantizeKind::QuatSmallestThree48 && typeId == TypeInfo<Quaternion>::RegisteredId()) {
                const auto &q = *static_cast<const Quaternion *>(value.Data());
                NetQuantize::WriteQuat48(writer, q.x, q.y, q.z, q.w);
                return true;
            }
            return false;
        }

        bool TryDecodeQuantized(const ReplicatedMember &member, std::span<const uint8_t> payload, Any &value)
        {
            const FieldQuantizeKind kind = member.quantize.kind;
            if (kind == FieldQuantizeKind::None || member.info == nullptr) {
                return false;
            }
            const Uuid &typeId = member.info->registeredId;
            ByteReader  reader(payload);
            if (kind == FieldQuantizeKind::BoundedFloat16 && typeId == TypeInfo<float>::RegisteredId()) {
                uint16_t q = 0;
                if (!reader.U16(q) || !reader.Rest().empty()) {
                    return false;
                }
                *static_cast<float *>(value.Data()) =
                    NetQuantize::DequantizeFloat16(q, member.quantize.minBound, member.quantize.maxBound);
                return true;
            }
            if (kind == FieldQuantizeKind::HalfFloat16 && typeId == TypeInfo<float>::RegisteredId()) {
                uint16_t h = 0;
                if (!reader.U16(h) || !reader.Rest().empty()) {
                    return false;
                }
                *static_cast<float *>(value.Data()) = NetQuantize::DecodeHalfFloat(h);
                return true;
            }
            if (kind == FieldQuantizeKind::BoundedVec3_16 && typeId == TypeInfo<Vector3>::RegisteredId()) {
                auto &v = *static_cast<Vector3 *>(value.Data());
                return NetQuantize::ReadVec3Quantized16(reader, v.x, v.y, v.z, member.quantize.minBound,
                                                        member.quantize.maxBound) &&
                       reader.Rest().empty();
            }
            if (kind == FieldQuantizeKind::OctahedralNormal32 && typeId == TypeInfo<Vector3>::RegisteredId()) {
                auto &v = *static_cast<Vector3 *>(value.Data());
                return NetQuantize::ReadOctahedralNormal32(reader, v.x, v.y, v.z) && reader.Rest().empty();
            }
            if (kind == FieldQuantizeKind::QuatSmallestThree48 && typeId == TypeInfo<Quaternion>::RegisteredId()) {
                auto &q = *static_cast<Quaternion *>(value.Data());
                return NetQuantize::ReadQuat48(reader, q.x, q.y, q.z, q.w) && reader.Rest().empty();
            }
            return false;
        }

        // Encode a member value with a 4-byte length prefix so a whole-record buffer can be split
        // back into fields without knowing each field's serialized size up front.
        void EncodeMember(const ReplicatedMember &member, const ComponentBase *component, std::vector<uint8_t> &out)
        {
            out.clear();
            if (member.getter == nullptr || member.info == nullptr || component == nullptr) {
                return;
            }
            const void *target = member.fromPersistentData ? component->GetPersistentData()
                                                           : static_cast<const void *>(component);
            if (target == nullptr) {
                return;
            }

            Any value = member.getter(target);

            std::vector<uint8_t> quantizedPayload;
            if (TryEncodeQuantized(member, value, quantizedPayload)) {
                const uint32_t size = static_cast<uint32_t>(quantizedPayload.size());
                out.resize(sizeof(uint32_t) + size);
                std::memcpy(out.data(), &size, sizeof(uint32_t));
                if (size > 0) {
                    std::memcpy(out.data() + sizeof(uint32_t), quantizedPayload.data(), size);
                }
                return;
            }

            OMemoryArchive      oarchive;
            BinaryOutputArchive archive(oarchive);
            archive.SaveObject(value.Data(), member.info->registeredId);

            const uint32_t size = static_cast<uint32_t>(oarchive.Size());
            out.resize(sizeof(uint32_t) + size);
            std::memcpy(out.data(), &size, sizeof(uint32_t));
            if (size > 0) {
                std::memcpy(out.data() + sizeof(uint32_t), oarchive.Data(), size);
            }
        }

        void DecodeMember(const ReplicatedMember &member, ComponentBase *component, std::span<const uint8_t> blob)
        {
            if (member.getter == nullptr || member.setter == nullptr || member.info == nullptr ||
                component == nullptr) {
                return;
            }
            void *target = member.fromPersistentData ? component->GetPersistentData() : static_cast<void *>(component);
            if (target == nullptr) {
                return;
            }
            if (blob.size() < sizeof(uint32_t)) {
                return;
            }

            uint32_t size = 0;
            std::memcpy(&size, blob.data(), sizeof(uint32_t));
            if (size > blob.size() - sizeof(uint32_t)) {
                return;
            }

            Any value = member.getter(target);
            if (member.quantize.kind != FieldQuantizeKind::None && IsQuantizeCompatible(member, member.quantize)) {
                if (TryDecodeQuantized(member, blob.subspan(sizeof(uint32_t), size), value)) {
                    member.setter(target, value.Data());
                }
                return;
            }

            IMemoryArchive     iarchive(blob.data() + sizeof(uint32_t), size);
            BinaryInputArchive archive(iarchive);

            archive.LoadObject(value.Data(), member.info->registeredId);
            member.setter(target, value.Data());
        }
    } // namespace

    bool IsApplyingReplication()
    {
        return g_applyingReplication;
    }

    ReplicationApplyScope::ReplicationApplyScope() : previous(g_applyingReplication)
    {
        g_applyingReplication = true;
    }

    ReplicationApplyScope::~ReplicationApplyScope()
    {
        g_applyingReplication = previous;
    }

    void ActorReplicationRecord::Encode(std::vector<uint8_t> &out) const
    {
        out.clear();
        if (type == nullptr || component == nullptr) {
            return;
        }

        std::vector<uint8_t> field;
        for (const auto &member : type->members) {
            EncodeMember(member, component, field);
            out.insert(out.end(), field.begin(), field.end());
        }
    }

    void ActorReplicationRecord::Apply(std::span<const uint8_t> data)
    {
        if (type == nullptr || component == nullptr) {
            return;
        }

        ReplicationApplyScope scope;

        size_t offset = 0;
        for (const auto &member : type->members) {
            if (offset + sizeof(uint32_t) > data.size()) {
                break;
            }
            uint32_t size = 0;
            std::memcpy(&size, data.data() + offset, sizeof(uint32_t));
            if (size > data.size() - offset - sizeof(uint32_t)) {
                break;
            }
            const size_t blobSize = sizeof(uint32_t) + static_cast<size_t>(size);
            DecodeMember(member, component, data.subspan(offset, blobSize));
            offset += blobSize;
        }
    }

    void ActorReplicationRecord::EncodeField(uint32_t index, std::vector<uint8_t> &out) const
    {
        out.clear();
        if (type == nullptr || component == nullptr || index >= type->members.size()) {
            return;
        }
        EncodeMember(type->members[index], component, out);
    }

    void ActorReplicationRecord::ApplyField(uint32_t index, std::span<const uint8_t> data)
    {
        if (type == nullptr || component == nullptr || index >= type->members.size()) {
            return;
        }
        ReplicationApplyScope scope;
        DecodeMember(type->members[index], component, data);
    }

    void ActorReplicationSource::RegisterComponent(const Uuid &componentTypeId, ReplicationTypeId replicationTypeId)
    {
        auto *context = SerializationContext::Get();
        auto *node    = context->FindTypeById(componentTypeId);
        if (node == nullptr) {
            return;
        }

        ActorReplicationType entry;
        entry.componentTypeId = componentTypeId;
        entry.type            = replicationTypeId;

        auto appendMembers = [&](const TypeNode *typeNode, bool fromPersistentData) {
            if (typeNode == nullptr) {
                return;
            }
            for (const auto &[name, member] : typeNode->members) {
                if (!IsReplicated(member) || member.setterFn == nullptr || member.getterConstFn == nullptr) {
                    continue;
                }
                ReplicatedMember repMember;
                repMember.name               = name;
                repMember.info               = member.info;
                repMember.setter             = member.setterFn;
                repMember.getter             = member.getterConstFn;
                repMember.fromPersistentData = fromPersistentData;
                entry.members.push_back(std::move(repMember));
            }
        };

        appendMembers(node, false);
        if (const TypeInfoRT *persistentType = ComponentFactory::Get()->GetPersistentDataType(componentTypeId)) {
            appendMembers(context->FindTypeById(persistentType->registeredId), true);
        }

        typeIndex[replicationTypeId]         = types.size();
        componentTypeLookup[componentTypeId] = types.size();
        types.push_back(std::move(entry));
    }

    bool ActorReplicationSource::SetFieldQuantization(ReplicationTypeId replicationTypeId, const QuantizedFieldSpec &spec)
    {
        if (static_cast<uint8_t>(spec.kind) >= static_cast<uint8_t>(FieldQuantizeKind::Count)) {
            return false;
        }
        ActorReplicationType *type = FindType(replicationTypeId);
        if (type == nullptr) {
            return false;
        }
        for (auto &member : type->members) {
            if (member.name == spec.fieldName) {
                if (!IsQuantizeCompatible(member, spec)) {
                    return false;
                }
                member.quantize = spec;
                return true;
            }
        }
        return false;
    }

    ActorReplicationType *ActorReplicationSource::FindType(ReplicationTypeId type)
    {
        auto iter = typeIndex.find(type);
        return iter != typeIndex.end() ? &types[iter->second] : nullptr;
    }

    ActorReplicationSource::ActorReplicationSource(World &world) : world(world)
    {
        for (const auto &actor : world.GetActors()) {
            actorIndex[EntityIdFor(actor->GetUuid())] = actor.get();
        }
        WorldEvent::Connect(&world, this);
    }

    ActorReplicationSource::~ActorReplicationSource()
    {
        WorldEvent::DisConnect(this);
    }

    void ActorReplicationSource::EnableRevisionTracking(bool enabled)
    {
        revisionTracking = enabled;
        if (enabled) {
            for (const auto &entry : actorIndex) {
                if (actorRevisions.find(entry.first) == actorRevisions.end()) {
                    actorRevisions[entry.first] = 1;
                }
            }
        }
    }

    void ActorReplicationSource::MarkDirty(const Uuid &actorUuid)
    {
        const ReplicatedEntityId entity = EntityIdFor(actorUuid);
        const auto it = actorRevisions.find(entity);
        if (it == actorRevisions.end()) {
            actorRevisions[entity] = 2;
            return;
        }
        ++it->second;
        if (it->second == 0) {
            it->second = 1;
        }
    }

    uint32_t ActorReplicationSource::GetRevision(const Uuid &actorUuid) const
    {
        if (!revisionTracking) {
            return 0;
        }
        const auto it = actorRevisions.find(EntityIdFor(actorUuid));
        return it == actorRevisions.end() ? 1u : it->second;
    }

    void ActorReplicationSource::SyncSpatialPositions()
    {
        if (spatialIndex == nullptr) {
            return;
        }
        for (const auto &entry : actorIndex) {
            Actor *actor = entry.second;
            if (actor == nullptr) {
                continue;
            }
            const auto *trans = actor->GetComponent<TransformComponent>();
            if (trans == nullptr) {
                continue;
            }
            const Vector3 &pos = trans->GetWorldTransform().translation;
            spatialIndex->Upsert(entry.first, SpatialPosition{pos.x, pos.y, pos.z});
        }
    }

    void ActorReplicationSource::OnActorAttached(Actor *actor)
    {
        if (actor != nullptr) {
            const ReplicatedEntityId entity = EntityIdFor(actor->GetUuid());
            actorIndex[entity] = actor;
            if (revisionTracking && actorRevisions.find(entity) == actorRevisions.end()) {
                actorRevisions[entity] = 1;
            }
        }
    }

    void ActorReplicationSource::OnActorDetached(Actor *actor)
    {
        if (actor != nullptr) {
            const ReplicatedEntityId entity = EntityIdFor(actor->GetUuid());
            actorIndex.erase(entity);
            actorRevisions.erase(entity);
            if (spatialIndex != nullptr) {
                spatialIndex->Remove(entity);
            }
        }
    }

    ReplicatedEntityId ActorReplicationSource::EntityIdFor(const Uuid &id)
    {
        // Deterministic 64-bit identity derived from the full 128-bit uuid (uniform distribution);
        // both peers compute the same value, so no mapping needs to be transmitted.
        return id.word[0] ^ (id.word[1] * 0x9E3779B97F4A7C15ull);
    }

    Actor *ActorReplicationSource::FindActor(ReplicatedEntityId entity) const
    {
        auto iter = actorIndex.find(entity);
        return iter != actorIndex.end() ? iter->second : nullptr;
    }

    void ActorReplicationSource::ForEachRecord(const std::function<void(IReplicationRecord &)> &fn)
    {
        // Group replicated components by type (dense buckets), independent of actor storage layout.
        for (auto &entry : types) {
            entry.bucket.clear();
        }

        for (const auto &actor : world.GetActors()) {
            for (const auto &[storageId, component] : actor->GetComponents()) {
                auto lookup = componentTypeLookup.find(component->GetTypeId());
                if (lookup != componentTypeLookup.end()) {
                    types[lookup->second].bucket.emplace_back(component.get());
                }
            }
        }

        for (auto &entry : types) {
            std::sort(entry.bucket.begin(), entry.bucket.end(),
                      [](const ComponentBase *a, const ComponentBase *b) { return a->GetActor()->GetUuid() < b->GetActor()->GetUuid(); });

            for (auto *component : entry.bucket) {
                if (component == nullptr || component->GetActor() == nullptr) {
                    continue;
                }
                scratch.type      = &entry;
                scratch.component = component;
                scratch.entity    = EntityIdFor(component->GetActor()->GetUuid());
                scratch.revision  = GetRevision(component->GetActor()->GetUuid());
                fn(scratch);
            }
        }
    }

    IReplicationRecord *ActorReplicationSource::CreateReplica(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        auto *entry = FindType(type);
        if (entry == nullptr) {
            return nullptr;
        }

        auto *actor = FindActor(entity);
        if (actor == nullptr) {
            return nullptr;
        }

        auto *component = actor->GetComponent(entry->componentTypeId);
        if (component == nullptr) {
            component = actor->AddComponent(entry->componentTypeId);
        }
        if (component == nullptr) {
            return nullptr;
        }

        scratch.type      = entry;
        scratch.component = component;
        scratch.entity    = entity;
        return &scratch;
    }

    bool ActorReplicationSource::DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        auto *entry = FindType(type);
        if (entry == nullptr) {
            return true;
        }
        if (auto *actor = FindActor(entity)) {
            return !actor->GetComponent(entry->componentTypeId) || actor->RemoveComponent(entry->componentTypeId);
        }
        return true;
    }

    IReplicationRecord *ActorReplicationSource::FindReplica(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        auto *entry = FindType(type);
        if (entry == nullptr) {
            return nullptr;
        }
        auto *actor = FindActor(entity);
        if (actor == nullptr) {
            return nullptr;
        }
        auto *component = actor->GetComponent(entry->componentTypeId);
        if (component == nullptr) {
            return nullptr;
        }

        scratch.type      = entry;
        scratch.component = component;
        scratch.entity    = entity;
        return &scratch;
    }

} // namespace sky::net
