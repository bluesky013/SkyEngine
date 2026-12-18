//
// Created on 2026/10/03.
//

#include <network/world/ActorReplicationSource.h>

#include <core/archive/MemoryStreamArchive.h>
#include <core/environment/Singleton.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector3.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/world/Actor.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <network/detail/ByteCodec.h>
#include <network/replication/NetQuantize.h>
#include <network/replication/SpatialInterest.h>
#include <network/world/DynamicReplicatedComponent.h>
#include <network/world/NetIdentityComponent.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <thread>
#include <unordered_set>

namespace sky::net {

    namespace detail {

        // Process-wide cross-DLL per-thread apply depth registry (named type for stable Singleton ID).
        class ReplicationApplyRegistry final : public Singleton<ReplicationApplyRegistry> {
        public:
            void Enter()
            {
                std::lock_guard<std::mutex> lock(mutex);
                ++depths[std::this_thread::get_id()];
            }

            void Leave()
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto                  it = depths.find(std::this_thread::get_id());
                if (it != depths.end() && it->second > 0u) {
                    --it->second;
                }
            }

            bool IsActive() const
            {
                std::lock_guard<std::mutex> lock(mutex);
                const auto                  it = depths.find(std::this_thread::get_id());
                return it != depths.end() && it->second > 0u;
            }

        private:
            friend class Singleton<ReplicationApplyRegistry>;
            ReplicationApplyRegistry() = default;

            mutable std::mutex                            mutex;
            std::unordered_map<std::thread::id, uint32_t> depths;
        };

    } // namespace detail

    namespace {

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
            if (kind == FieldQuantizeKind::None || member.info == nullptr || value.Data() == nullptr) {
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
            if (kind == FieldQuantizeKind::None || member.info == nullptr || value.Data() == nullptr) {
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
                const float decoded = NetQuantize::DecodeHalfFloat(h);
                if (!std::isfinite(decoded)) {
                    return false;
                }
                *static_cast<float *>(value.Data()) = decoded;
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

        bool IsFiniteNumericValue(const TypeInfoRT *info, const void *data)
        {
            if (info == nullptr || data == nullptr) {
                return false;
            }
            const Uuid &typeId = info->registeredId;
            if (typeId == TypeInfo<float>::RegisteredId()) {
                return std::isfinite(*static_cast<const float *>(data));
            }
            if (typeId == TypeInfo<double>::RegisteredId()) {
                return std::isfinite(*static_cast<const double *>(data));
            }
            if (typeId == TypeInfo<Vector3>::RegisteredId()) {
                const auto &v = *static_cast<const Vector3 *>(data);
                return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
            }
            if (typeId == TypeInfo<Quaternion>::RegisteredId()) {
                const auto &q = *static_cast<const Quaternion *>(data);
                return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w);
            }
            return true;
        }

        // Encodes raw field bytes (no outer length prefix; SnapshotCodec and Record::Encode add their own framing).
        bool EncodeMemberPayload(const ReplicatedMember &member, const ComponentBase *component,
                                 std::vector<uint8_t> &out)
        {
            out.clear();
            if (member.getter == nullptr || member.info == nullptr || component == nullptr) {
                return false;
            }
            const void *target = member.fromPersistentData ? component->GetPersistentData()
                                                           : const_cast<ComponentBase *>(component)->GetReflectedObject();
            if (target == nullptr) {
                return false;
            }

            const Any value = member.getter(target);
            if (value.Data() == nullptr) {
                return false;
            }

            if (TryEncodeQuantized(member, value, out)) {
                return true;
            }

            auto *context = SerializationContext::Get();
            if (context == nullptr || context->FindTypeById(member.info->registeredId) == nullptr) {
                return false;
            }

            OMemoryArchive      oarchive;
            BinaryOutputArchive archive(oarchive);
            archive.SaveObject(value.Data(), member.info->registeredId);
            if (!archive.IsValid()) {
                return false;
            }

            if (oarchive.Size() > 0) {
                const auto *bytes = reinterpret_cast<const uint8_t *>(oarchive.Data());
                out.assign(bytes, bytes + oarchive.Size());
            }
            return true;
        }

        bool DecodeMemberToAny(const ReplicatedMember &member, ComponentBase *component,
                               std::span<const uint8_t> payload, Any &outValue)
        {
            if (member.getter == nullptr || member.setter == nullptr || member.info == nullptr ||
                component == nullptr) {
                return false;
            }
            void *target = member.fromPersistentData ? component->GetPersistentData() : component->GetReflectedObject();
            if (target == nullptr) {
                return false;
            }

            Any value = member.getter(target);
            if (value.Data() == nullptr) {
                return false;
            }

            if (member.quantize.kind != FieldQuantizeKind::None && IsQuantizeCompatible(member, member.quantize)) {
                if (!TryDecodeQuantized(member, payload, value)) {
                    return false;
                }
            } else {
                auto *context = SerializationContext::Get();
                if (context == nullptr || context->FindTypeById(member.info->registeredId) == nullptr) {
                    return false;
                }
                IMemoryArchive     iarchive(payload.data(), payload.size());
                BinaryInputArchive archive(iarchive);
                archive.LoadObject(value.Data(), member.info->registeredId);
                if (!archive.IsValid() || archive.GetRemainingBytes() != 0u) {
                    return false;
                }
            }

            if (!IsFiniteNumericValue(member.info, value.Data())) {
                return false;
            }
            outValue = std::move(value);
            return true;
        }

        bool CommitMemberValue(const ReplicatedMember &member, ComponentBase *component, const Any &value)
        {
            void *target = member.fromPersistentData ? component->GetPersistentData() : component->GetReflectedObject();
            if (target == nullptr || value.Data() == nullptr) {
                return false;
            }
            const Any original = member.fromPersistentData ? member.getter(target) : Any{};
            if (!member.setter(target, value.Data())) {
                return false;
            }
            if (member.fromPersistentData) {
                std::string validationError;
                if (!component->ValidatePersistentData(component->GetPersistentData(), validationError)) {
                    if (original.Data() != nullptr) {
                        (void)member.setter(target, original.Data());
                    }
                    return false;
                }
                component->NotifyDataChanged();
            }
            return true;
        }

        bool DecodeAndCommitMember(const ReplicatedMember &member, ComponentBase *component,
                                   std::span<const uint8_t> payload)
        {
            Any value;
            if (!DecodeMemberToAny(member, component, payload, value)) {
                return false;
            }
            return CommitMemberValue(member, component, value);
        }

        ReplicationCondition ExtractCondition(const serialize::TypeMemberNode &member)
        {
            const auto it = member.properties.find(static_cast<uint32_t>(CommonPropertyKey::REPLICATION_CONDITION));
            if (it == member.properties.end()) {
                return ReplicationCondition::Always;
            }
            if (const auto *c = it->second.GetAsConst<ReplicationCondition>()) {
                if (static_cast<uint8_t>(*c) < static_cast<uint8_t>(ReplicationCondition::Count)) {
                    return *c;
                }
            }
            if (const auto *v8 = it->second.GetAsConst<uint8_t>()) {
                if (*v8 < static_cast<uint8_t>(ReplicationCondition::Count)) {
                    return static_cast<ReplicationCondition>(*v8);
                }
            }
            if (const auto *v32 = it->second.GetAsConst<uint32_t>()) {
                if (*v32 < static_cast<uint32_t>(ReplicationCondition::Count)) {
                    return static_cast<ReplicationCondition>(*v32);
                }
            }
            return ReplicationCondition::Always;
        }

    } // namespace

    bool IsApplyingReplication()
    {
        return Singleton<detail::ReplicationApplyRegistry>::Get()->IsActive();
    }

    ReplicationApplyScope::ReplicationApplyScope()
    {
        Singleton<detail::ReplicationApplyRegistry>::Get()->Enter();
    }

    ReplicationApplyScope::~ReplicationApplyScope()
    {
        Singleton<detail::ReplicationApplyRegistry>::Get()->Leave();
    }

    FieldMask ActorReplicationRecord::DirtyMask() const
    {
        return ~static_cast<FieldMask>(0);
    }

    uint32_t ActorReplicationRecord::Revision() const
    {
        if (type != nullptr && type->isDynamic && component != nullptr) {
            return static_cast<const DynamicReplicatedComponent *>(component)->Revision();
        }
        return revision;
    }

    uint32_t ActorReplicationRecord::FieldCount() const
    {
        if (type == nullptr || type->isDynamic) {
            return 0u;
        }
        return static_cast<uint32_t>(type->members.size());
    }

    void ActorReplicationRecord::Encode(std::vector<uint8_t> &out) const
    {
        out.clear();
        if (type == nullptr || component == nullptr) {
            return;
        }
        if (type->isDynamic) {
            static_cast<const DynamicReplicatedComponent *>(component)->EncodeAll(out);
            return;
        }

        ByteWriter writer(out);
        for (const auto &member : type->members) {
            if (!EncodeMemberPayload(member, component, fieldScratch)) {
                out.clear();
                return;
            }
            writer.U32(static_cast<uint32_t>(fieldScratch.size()));
            writer.Bytes(fieldScratch);
        }
    }

    void ActorReplicationRecord::Apply(std::span<const uint8_t> data)
    {
        (void)TryApply(data);
    }

    bool ActorReplicationRecord::TryApply(std::span<const uint8_t> data)
    {
        const ActorReplicationType *localType   = type;
        ComponentBase              *localComp   = component;
        const ReplicatedEntityId    localEntity = entity;
        const OnRepCallback         localOnRep  = (onRep != nullptr && *onRep) ? *onRep : OnRepCallback{};

        if (localType == nullptr || localComp == nullptr) {
            return false;
        }
        const Uuid compTypeId = localType->componentTypeId;

        ReplicationApplyScope scope;

        if (localType->isDynamic) {
            auto                 *dyn = static_cast<DynamicReplicatedComponent *>(localComp);
            std::vector<uint32_t> changedSlots;
            if (!dyn->ApplyAll(data, &changedSlots)) {
                return false;
            }
            if (localOnRep) {
                std::vector<std::string> names;
                names.reserve(changedSlots.size());
                for (const uint32_t slotIdx : changedSlots) {
                    names.emplace_back(dyn->SlotName(slotIdx));
                }
                for (const auto &name : names) {
                    localOnRep(localEntity, compTypeId, name);
                }
            }
            return true;
        }

        // Phase 1: parse and decode all members without mutating live component state.
        ByteReader       reader(data);
        std::vector<Any> decoded;
        decoded.reserve(localType->members.size());
        for (const auto &member : localType->members) {
            uint32_t                 size = 0;
            std::span<const uint8_t> payload;
            if (!reader.U32(size) || !reader.Bytes(size, payload)) {
                return false;
            }
            Any value;
            if (!DecodeMemberToAny(member, localComp, payload, value)) {
                return false;
            }
            decoded.push_back(std::move(value));
        }
        if (!reader.Rest().empty()) {
            return false;
        }

        // Phase 2: commit decoded values, then fire OnRep callbacks using stack-copied names.
        std::vector<std::string> repNames;
        if (localOnRep) {
            repNames.reserve(localType->members.size());
        }
        for (size_t i = 0; i < localType->members.size(); ++i) {
            if (!CommitMemberValue(localType->members[i], localComp, decoded[i])) {
                return false;
            }
            if (localOnRep) {
                repNames.push_back(localType->members[i].name);
            }
        }
        for (const auto &name : repNames) {
            localOnRep(localEntity, compTypeId, name);
        }
        return true;
    }

    void ActorReplicationRecord::EncodeField(uint32_t index, std::vector<uint8_t> &out) const
    {
        out.clear();
        if (type == nullptr || component == nullptr || type->isDynamic || index >= type->members.size()) {
            return;
        }
        if (!EncodeMemberPayload(type->members[index], component, out)) {
            out.clear();
        }
    }

    void ActorReplicationRecord::ApplyField(uint32_t index, std::span<const uint8_t> data)
    {
        (void)TryApplyField(index, data);
    }

    bool ActorReplicationRecord::TryApplyField(uint32_t index, std::span<const uint8_t> data)
    {
        const ActorReplicationType *localType   = type;
        ComponentBase              *localComp   = component;
        const ReplicatedEntityId    localEntity = entity;
        const OnRepCallback         localOnRep  = (onRep != nullptr && *onRep) ? *onRep : OnRepCallback{};

        if (localType == nullptr || localComp == nullptr || localType->isDynamic ||
            index >= localType->members.size()) {
            return false;
        }
        const Uuid        compTypeId = localType->componentTypeId;
        const std::string fieldName  = localType->members[index].name;
        ReplicationApplyScope scope;
        if (!DecodeAndCommitMember(localType->members[index], localComp, data)) {
            return false;
        }
        if (localOnRep) {
            localOnRep(localEntity, compTypeId, fieldName);
        }
        return true;
    }

    void ActorReplicationSource::RegisterComponent(const Uuid &componentTypeId, ReplicationTypeId replicationTypeId)
    {
        if (componentTypeLookup.find(componentTypeId) != componentTypeLookup.end() ||
            typeIndex.find(replicationTypeId) != typeIndex.end()) {
            return;
        }
        auto *context = SerializationContext::Get();
        if (context == nullptr) {
            return;
        }
        const auto *node = context->FindTypeById(componentTypeId);
        if (node == nullptr) {
            return;
        }

        ActorReplicationType entry;
        entry.componentTypeId = componentTypeId;
        entry.type            = replicationTypeId;
        std::unordered_set<std::string_view> seenMembers;

        const auto appendMembers = [&](const TypeNode *startNode, bool fromPersistentData) {
            std::vector<const TypeNode *>      chain;
            std::unordered_set<const TypeNode *> visited;
            for (const TypeNode *cur = startNode; cur != nullptr && visited.insert(cur).second;
                 cur = cur->base == nullptr ? nullptr : context->FindTypeById(cur->base->registeredId)) {
                chain.push_back(cur);
            }
            std::reverse(chain.begin(), chain.end());
            for (const TypeNode *typeNode : chain) {
                for (const auto &[name, member] : typeNode->members) {
                    if (!IsReplicated(member) || member.setterFn == nullptr || member.getterConstFn == nullptr ||
                        member.info == nullptr || context->FindTypeById(member.info->registeredId) == nullptr) {
                        continue;
                    }
                    if (entry.members.size() >= MAX_FIELD_COUNT || !seenMembers.insert(name).second) {
                        continue;
                    }
                    ReplicatedMember repMember;
                    repMember.name               = name;
                    repMember.info               = member.info;
                    repMember.setter             = member.setterFn;
                    repMember.getter             = member.getterConstFn;
                    repMember.fromPersistentData = fromPersistentData;
                    repMember.condition          = ExtractCondition(member);
                    entry.members.push_back(std::move(repMember));
                }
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

    void ActorReplicationSource::RegisterDynamicComponent(ReplicationTypeId replicationTypeId)
    {
        const Uuid componentTypeId = TypeInfo<DynamicReplicatedComponent>::RegisteredId();
        if (componentTypeId == Uuid{} || componentTypeLookup.find(componentTypeId) != componentTypeLookup.end() ||
            typeIndex.find(replicationTypeId) != typeIndex.end()) {
            return;
        }
        ActorReplicationType entry;
        entry.componentTypeId = componentTypeId;
        entry.type            = replicationTypeId;
        entry.isDynamic       = true;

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

    bool ActorReplicationSource::SetFieldCondition(ReplicationTypeId replicationTypeId, std::string_view fieldName,
                                                   ReplicationCondition condition)
    {
        if (condition >= ReplicationCondition::Count) {
            return false;
        }
        ActorReplicationType *type = FindType(replicationTypeId);
        if (type == nullptr) {
            return false;
        }
        for (auto &member : type->members) {
            if (member.name == fieldName) {
                member.condition = condition;
                return true;
            }
        }
        return false;
    }

    const ActorReplicationType *ActorReplicationSource::FindType(ReplicationTypeId type) const
    {
        const auto iter = typeIndex.find(type);
        return iter != typeIndex.end() ? &types[iter->second] : nullptr;
    }

    ActorReplicationType *ActorReplicationSource::FindType(ReplicationTypeId type)
    {
        const auto iter = typeIndex.find(type);
        return iter != typeIndex.end() ? &types[iter->second] : nullptr;
    }

    ActorReplicationSource::ActorReplicationSource(World &world) : world(world)
    {
        sortedActors.reserve(world.GetActors().size());
        for (const auto &actor : world.GetActors()) {
            actorIndex[EntityIdFor(actor->GetUuid())] = actor.get();
            sortedActors.push_back(actor.get());
        }
        std::sort(sortedActors.begin(), sortedActors.end(),
                  [](const Actor *a, const Actor *b) { return a->GetUuid() < b->GetUuid(); });
        WorldEvent::Connect(&world, this);
    }

    ActorReplicationSource::~ActorReplicationSource()
    {
        WorldEvent::DisConnect(this);
    }

    void ActorReplicationSource::ClearActors()
    {
        if (spatialIndex != nullptr) {
            for (const auto &entry : actorIndex) {
                spatialIndex->Remove(entry.first);
            }
        }
        actorIndex.clear();
        sortedActors.clear();
        actorRevisions.clear();
        for (auto &entry : types) {
            entry.bucket.clear();
        }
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
        if (!revisionTracking) {
            return;
        }
        const ReplicatedEntityId entity = EntityIdFor(actorUuid);
        if (actorIndex.find(entity) == actorIndex.end()) {
            return;
        }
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
                spatialIndex->Remove(entry.first);
                continue;
            }
            const Vector3 &pos = trans->GetWorldTransform().translation;
            spatialIndex->Upsert(entry.first, SpatialPosition{pos.x, pos.y, pos.z});
        }
    }

    void ActorReplicationSource::InsertSortedActor(Actor *actor)
    {
        const auto pos = std::lower_bound(sortedActors.begin(), sortedActors.end(), actor,
                                          [](const Actor *a, const Actor *b) { return a->GetUuid() < b->GetUuid(); });
        if (pos == sortedActors.end() || *pos != actor) {
            sortedActors.insert(pos, actor);
        }
    }

    void ActorReplicationSource::RemoveSortedActor(Actor *actor)
    {
        const auto pos = std::lower_bound(sortedActors.begin(), sortedActors.end(), actor,
                                          [](const Actor *a, const Actor *b) { return a->GetUuid() < b->GetUuid(); });
        if (pos != sortedActors.end() && *pos == actor) {
            sortedActors.erase(pos);
        } else {
            sortedActors.erase(std::remove(sortedActors.begin(), sortedActors.end(), actor), sortedActors.end());
        }
    }

    void ActorReplicationSource::OnActorAttached(Actor *actor)
    {
        if (actor != nullptr) {
            const ReplicatedEntityId entity = EntityIdFor(actor->GetUuid());
            actorIndex[entity]              = actor;
            InsertSortedActor(actor);
            if (revisionTracking && actorRevisions.find(entity) == actorRevisions.end()) {
                actorRevisions[entity] = 1;
            }
        }
    }

    void ActorReplicationSource::OnActorDetached(Actor *actor)
    {
        if (actor != nullptr) {
            const ReplicatedEntityId entity = EntityIdFor(actor->GetUuid());
            const auto               it     = actorIndex.find(entity);
            if (it != actorIndex.end() && it->second == actor) {
                actorIndex.erase(it);
                actorRevisions.erase(entity);
                if (spatialIndex != nullptr) {
                    spatialIndex->Remove(entity);
                }
            }
            RemoveSortedActor(actor);
        }
    }

    ReplicatedEntityId ActorReplicationSource::EntityIdFor(const Uuid &id)
    {
        return id.word[0] ^ (id.word[1] * 0x9E3779B97F4A7C15ull);
    }

    Actor *ActorReplicationSource::FindActor(ReplicatedEntityId entity) const
    {
        const auto iter = actorIndex.find(entity);
        return iter != actorIndex.end() ? iter->second : nullptr;
    }

    FieldMask ActorReplicationSource::AllowedFieldsFor(const IReplicationRecord &record, ConnectionId connection,
                                                       bool isInitialSync) const
    {
        const ActorReplicationType *type = FindType(record.Type());
        if (type == nullptr || type->isDynamic || type->members.empty()) {
            return ~static_cast<FieldMask>(0);
        }
        bool hasCondition = false;
        for (const auto &m : type->members) {
            if (m.condition != ReplicationCondition::Always && m.condition != ReplicationCondition::OnChange) {
                hasCondition = true;
                break;
            }
        }
        if (!hasCondition) {
            return ~static_cast<FieldMask>(0);
        }

        SessionId viewerSession = INVALID_SESSION_ID;
        SessionId ownerSession  = INVALID_SESSION_ID;
        if (sessionResolver && IsValid(connection)) {
            viewerSession = sessionResolver(connection);
        }
        if (Actor *actor = FindActor(record.Entity())) {
            if (const auto *identity = actor->GetComponent<NetIdentityComponent>()) {
                ownerSession = identity->GetOwnerSession();
            }
        }
        const bool isOwner = IsValid(viewerSession) && IsValid(ownerSession) && viewerSession == ownerSession;

        FieldMask allowed = 0;
        const size_t count = std::min<size_t>(type->members.size(), MAX_FIELD_COUNT);
        for (size_t i = 0; i < count; ++i) {
            const ReplicationCondition cond = type->members[i].condition;
            bool                       ok   = true;
            switch (cond) {
            case ReplicationCondition::Always:
            case ReplicationCondition::OnChange:
                ok = true;
                break;
            case ReplicationCondition::InitialOnly:
                ok = isInitialSync;
                break;
            case ReplicationCondition::OwnerOnly:
                ok = isOwner;
                break;
            case ReplicationCondition::SkipOwner:
                ok = !isOwner;
                break;
            case ReplicationCondition::Count:
                ok = false;
                break;
            }
            if (ok) {
                allowed |= (static_cast<FieldMask>(1u) << i);
            }
        }
        return allowed;
    }

    void ActorReplicationSource::ForEachRecord(const std::function<void(IReplicationRecord &)> &fn)
    {
        for (auto &entry : types) {
            entry.bucket.clear();
        }

        for (Actor *actor : sortedActors) {
            if (actor == nullptr) {
                continue;
            }
            for (const auto &[storageId, component] : actor->GetComponents()) {
                const auto lookup = componentTypeLookup.find(component->GetTypeId());
                if (lookup != componentTypeLookup.end()) {
                    types[lookup->second].bucket.emplace_back(component.get());
                }
            }
        }

        for (auto &entry : types) {
            for (auto *component : entry.bucket) {
                if (component == nullptr || component->GetActor() == nullptr) {
                    continue;
                }
                scratch.type      = &entry;
                scratch.component = component;
                scratch.entity    = EntityIdFor(component->GetActor()->GetUuid());
                scratch.revision  = GetRevision(component->GetActor()->GetUuid());
                scratch.onRep     = &onRepCallback;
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
        scratch.revision  = GetRevision(actor->GetUuid());
        scratch.onRep     = &onRepCallback;
        return &scratch;
    }

    bool ActorReplicationSource::DestroyReplica(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        const auto *entry = FindType(type);
        if (entry == nullptr) {
            return true;
        }
        // Core Transform/NetIdentity components stay attached while the client actor lives.
        if (entry->componentTypeId == TypeInfo<TransformComponent>::RegisteredId() ||
            entry->componentTypeId == TypeInfo<NetIdentityComponent>::RegisteredId()) {
            return true;
        }
        if (Actor *actor = FindActor(entity)) {
            return !actor->GetComponent(entry->componentTypeId) || actor->RemoveComponent(entry->componentTypeId);
        }
        return true;
    }

    IReplicationRecord *ActorReplicationSource::FindReplica(ReplicatedEntityId entity, ReplicationTypeId type)
    {
        const auto *entry = FindType(type);
        if (entry == nullptr) {
            return nullptr;
        }
        Actor *actor = FindActor(entity);
        if (actor == nullptr) {
            return nullptr;
        }
        ComponentBase *component = actor->GetComponent(entry->componentTypeId);
        if (component == nullptr) {
            return nullptr;
        }

        scratch.type      = entry;
        scratch.component = component;
        scratch.entity    = entity;
        scratch.revision  = GetRevision(actor->GetUuid());
        scratch.onRep     = &onRepCallback;
        return &scratch;
    }

    bool ActorReplicationSource::CaptureActorState(const Uuid &actorUuid, std::vector<uint8_t> &out) const
    {
        Actor *actor = world.GetActorByUuid(actorUuid);
        if (actor == nullptr) {
            return false;
        }
        const ReplicatedEntityId entity = EntityIdFor(actorUuid);
        struct EncodedEntry {
            ReplicationTypeId    typeId = 0;
            std::vector<uint8_t> blob;
        };
        std::vector<EncodedEntry> entries;
        for (const auto &typeEntry : types) {
            ComponentBase *component = actor->GetComponent(typeEntry.componentTypeId);
            if (component == nullptr) {
                continue;
            }
            ActorReplicationRecord rec;
            rec.type      = &typeEntry;
            rec.component = component;
            rec.entity    = entity;
            EncodedEntry item;
            item.typeId = typeEntry.type;
            rec.Encode(item.blob);
            entries.push_back(std::move(item));
        }

        out.clear();
        ByteWriter writer(out);
        writer.U16(static_cast<uint16_t>(entries.size()));
        for (const auto &item : entries) {
            writer.U32(item.typeId);
            writer.U32(static_cast<uint32_t>(item.blob.size()));
            writer.Bytes(item.blob);
        }
        return true;
    }

    bool ActorReplicationSource::RestoreActorState(const Uuid &actorUuid, std::span<const uint8_t> data)
    {
        Actor *actor = world.GetActorByUuid(actorUuid);
        if (actor == nullptr) {
            return false;
        }
        ByteReader reader(data);
        uint16_t   count = 0;
        if (!reader.U16(count) || count > types.size()) {
            return false;
        }

        // Phase 1: validate framing, duplicate typeIds, and type registry before mutating the actor.
        struct ParsedComponent {
            const ActorReplicationType *entry = nullptr;
            std::span<const uint8_t>    blob;
        };
        std::vector<ParsedComponent>          parsed;
        std::unordered_set<ReplicationTypeId> seenTypes;
        parsed.reserve(count);
        for (uint16_t i = 0; i < count; ++i) {
            uint32_t                 typeId   = 0;
            uint32_t                 blobSize = 0;
            std::span<const uint8_t> blobSpan;
            if (!reader.U32(typeId) || !reader.U32(blobSize) || !reader.Bytes(blobSize, blobSpan)) {
                return false;
            }
            const ActorReplicationType *entry = FindType(typeId);
            if (entry == nullptr || !seenTypes.insert(typeId).second) {
                return false;
            }
            parsed.push_back(ParsedComponent{entry, blobSpan});
        }
        if (!reader.Rest().empty()) {
            return false;
        }

        // Phase 2: apply directly onto the resolved Actor* and roll back newly added components on error.
        const ReplicatedEntityId entity = EntityIdFor(actorUuid);
        std::vector<Uuid>        addedComponents;
        for (const auto &item : parsed) {
            ComponentBase *component = actor->GetComponent(item.entry->componentTypeId);
            const bool     added     = (component == nullptr);
            if (added) {
                component = actor->AddComponent(item.entry->componentTypeId);
                if (component == nullptr) {
                    for (const Uuid &addedId : addedComponents) {
                        (void)actor->RemoveComponent(addedId);
                    }
                    return false;
                }
                addedComponents.push_back(item.entry->componentTypeId);
            }
            ActorReplicationRecord rec;
            rec.type      = item.entry;
            rec.component = component;
            rec.entity    = entity;
            if (!rec.TryApply(item.blob)) {
                for (const Uuid &addedId : addedComponents) {
                    (void)actor->RemoveComponent(addedId);
                }
                return false;
            }
        }
        MarkDirty(actorUuid);
        return true;
    }

} // namespace sky::net
