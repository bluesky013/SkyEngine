#include <aurora/adaptor/renderer/RenderSceneBridge.h>

#include <algorithm>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/InstancedStaticMeshComponent.h>
#include <aurora/adaptor/components/LodGroupComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/SpotLightComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <aurora/pipeline/ScenePostProcess.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <cmath>
#include <framework/interface/Interface.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <map>
#include <numbers>
#include <set>
#include <tuple>

namespace sky::aurora {
    namespace {
        using Key = std::tuple<Uuid, Uuid, uint32_t, uint32_t>;
        float MaxAxisScale(const Matrix4 &world)
        {
            const auto axis = [](float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); };
            const float s   = std::max({axis(world.v[0], world.v[1], world.v[2]), axis(world.v[4], world.v[5], world.v[6]),
                                        axis(world.v[8], world.v[9], world.v[10])});
            return std::isfinite(s) && s > 1e-6f ? s : 1.f;
        }
        auto ResourceKey(const RenderResourceKey &key)
        {
            return std::tuple{key.product, key.revision, key.usageVariant, key.deviceEpoch};
        }
        bool SameMeshSemantics(const std::optional<RenderMeshDesc> &a, const std::optional<RenderMeshDesc> &b)
        {
            if (a.has_value() != b.has_value())
                return false;
            if (!a)
                return true;
            return a->mesh.resource == b->mesh.resource && a->material.resource == b->material.resource && a->subMesh == b->subMesh &&
                   a->castShadow == b->castShadow && a->receiveShadow == b->receiveShadow;
        }
        Matrix4 WorldMatrix(Actor &actor)
        {
            const auto *transform = actor.GetComponent<TransformComponent>();
            return (transform != nullptr) ? transform->GetWorldMatrix() : RenderIdentityMatrix();
        }
        Vector3 Direction(const Matrix4 &world)
        {
            const Vector3 v{-world.v[8], -world.v[9], -world.v[10]};
            const float   length = std::sqrt((v.x * v.x) + (v.y * v.y) + (v.z * v.z));
            return length > 0.00001f ? v / length : Vector3{0, 0, -1};
        }
        bool ValidNormalMatrix(const Matrix4 &matrix)
        {
            const float determinant = matrix.Determinant();
            return std::isfinite(determinant) && determinant != 0.f &&
                   std::all_of(std::begin(matrix.v), std::end(matrix.v), [](float value) { return std::isfinite(value); });
        }
        struct GeometryDiff {
            bool transform  = false;
            bool mesh       = false;
            bool capability = false;
            bool ready      = false;
            bool Any() const
            {
                return transform || mesh || capability || ready;
            }
            bool Semantic() const
            {
                return transform || mesh || capability;
            }
        };
        GeometryDiff DiffGeometryInstance(const SceneGeometryInstance &previous, SceneGeometryInstance &current)
        {
            GeometryDiff diff;
            diff.transform  = !std::equal(std::begin(current.world.v), std::end(current.world.v), std::begin(previous.world.v));
            diff.mesh       = current.mesh != previous.mesh || current.generation != previous.generation;
            diff.capability = current.material != previous.material || current.visibilityMask != previous.visibilityMask;
            if (previous.resources && current.resources) {
                diff.mesh |= previous.resources->parts.size() != current.resources->parts.size();
                diff.capability |= previous.resources->parts.size() != current.resources->parts.size();
                for (size_t j = 0; j < std::min(previous.resources->parts.size(), current.resources->parts.size()); ++j) {
                    const auto &x = previous.resources->parts[j], &y = current.resources->parts[j];
                    diff.mesh |= x.part != y.part || x.mesh.resource != y.mesh.resource;
                    diff.capability |= x.surface != y.surface || x.material.resource != y.material.resource;
                }
            }
            // Equal resource keys promise immutable bytes; a producer may return a fresh shared owner each extraction.
            if (!diff.mesh && !diff.capability && current.state == SceneGeometryState::READY && previous.state == SceneGeometryState::READY)
                current.resources = previous.resources;
            const bool bounds = current.bounds.has_value() != previous.bounds.has_value() ||
                                (current.bounds && previous.bounds &&
                                 (current.bounds->min != previous.bounds->min || current.bounds->max != previous.bounds->max));
            diff.ready = current.state != previous.state || current.resources != previous.resources || bounds || current.message != previous.message;
            current.transformRevision  = previous.transformRevision + uint64_t(diff.transform);
            current.geometryRevision   = previous.geometryRevision + uint64_t(diff.mesh);
            current.capabilityRevision = previous.capabilityRevision + uint64_t(diff.capability);
            current.readinessRevision  = previous.readinessRevision + uint64_t(diff.ready);
            return diff;
        }
    } // namespace

    struct RenderSceneBridge::Impl final : IWorldEvent, ISceneComponentEvent {
        using ResourceId = decltype(ResourceKey({}));
        struct SkeletalInstance {
            SkeletalMeshComponentData                     config;
            Uuid                                          generation = Uuid::Create();
            std::shared_ptr<const SceneSkeletalResources> resources;
            std::shared_ptr<const RenderSkinningData>     skinning;
            Matrix4                                       world = RenderIdentityMatrix();
        };
        std::map<std::pair<Uuid, Uuid>, SkeletalInstance>                          skeletal;
        std::map<std::pair<Uuid, Uuid>, std::shared_ptr<const RenderInstanceData>> instancedBatches;
        uint64_t                                                                   nextInstanceBatchRevision = 0;
        struct Slot {
            RenderEntityRef    id;
            CreateRenderEntity state;
            uint64_t           revision = 0;
            bool               occupied = false, retiring = false, destroyQueued = false;
        };
        struct TransformWatch final : ITransformEvent {
            explicit TransformWatch(Actor *actor, uint64_t &revision, std::set<Uuid> &dirtyActors)
                : actor(actor), revision(revision), dirtyActors(dirtyActors)
            {
                TransformEvent::Connect(actor, this);
            }
            ~TransformWatch()
            {
                TransformEvent::DisConnect(actor, this);
            }
            void OnTransformChanged(const Transform &, const Transform &) override
            {
                dirty = true;
                ++revision;
                dirtyActors.insert(actor->GetUuid());
            }
            const Matrix4 &Read()
            {
                if (dirty) {
                    matrix = WorldMatrix(*actor);
                    dirty  = false;
                }
                return matrix;
            }
            uint64_t       &revision;
            std::set<Uuid> &dirtyActors;
            Actor          *actor;
            bool            dirty = true;
            Matrix4         matrix;
        };
        Impl(RendererInfo value, std::shared_ptr<ISceneResourceSource> source) : info(value), resources(std::move(source))
        {
        }
        ~Impl()
        {
            Bind(nullptr);
        }

        void RetireSlot(uint32_t index)
        {
            if (index < slots.size()) {
                slots[index].retiring = true;
                pendingDestroySlots.push_back(index);
            }
        }
        void DecrementResourceRef(const ResourceId &res)
        {
            const auto it = resourceRefCounts.find(res);
            if (it == resourceRefCounts.end()) {
                return;
            }
            if (it->second <= 1u) {
                resourceRefCounts.erase(it);
                zeroRefResources.insert(res);
            } else {
                --it->second;
            }
        }
        void ReplaceResourceSet(std::set<ResourceId> &current, std::set<ResourceId> next)
        {
            for (const auto &res : current) {
                if (!next.contains(res)) {
                    DecrementResourceRef(res);
                }
            }
            for (const auto &res : next) {
                if (!current.contains(res)) {
                    ++resourceRefCounts[res];
                }
            }
            current = std::move(next);
        }
        void ReplaceActorResources(const Uuid &actorId, std::set<ResourceId> next)
        {
            const auto it = actorResources.find(actorId);
            if (it == actorResources.end()) {
                if (!next.empty()) {
                    for (const auto &res : next) {
                        ++resourceRefCounts[res];
                    }
                    actorResources.emplace(actorId, std::move(next));
                }
                return;
            }
            ReplaceResourceSet(it->second, std::move(next));
            if (it->second.empty()) {
                actorResources.erase(it);
            }
        }
        void ReplaceEnvironmentResources(std::set<ResourceId> next)
        {
            ReplaceResourceSet(environmentResources, std::move(next));
        }

        void Remove(const Uuid &actor, const Uuid *component = nullptr)
        {
            if (environmentActor == actor && (!component || *component == TypeInfo<EnvironmentComponent>::RegisteredId()))
                retainedEnvironment.reset();
            if (!component || *component == TypeInfo<EnvironmentComponent>::RegisteredId())
                environmentActors.erase(actor);
            if (!component || *component == TypeInfo<SkeletalMeshComponent>::RegisteredId())
                skeletalActors.erase(actor);
            if (!component || *component == TypeInfo<DirectLightComponent>::RegisteredId())
                directLightActors.erase(actor);
            ++geometryRevision;
            instanceGenerations.erase(actor);
            std::erase_if(skeletal, [&](const auto &item) { return item.first.first == actor && (!component || item.first.second == *component); });
            std::erase_if(instancedBatches,
                          [&](const auto &item) { return item.first.first == actor && (!component || item.first.second == *component); });
            if (const auto keysIt = actorKeys.find(actor); keysIt != actorKeys.end()) {
                if (!component) {
                    for (const auto &key : keysIt->second) {
                        if (const auto activeIt = active.find(key); activeIt != active.end()) {
                            RetireSlot(activeIt->second);
                            active.erase(activeIt);
                        }
                    }
                    actorKeys.erase(keysIt);
                } else {
                    std::erase_if(keysIt->second, [&](const Key &key) {
                        if (std::get<1>(key) != *component) {
                            return false;
                        }
                        if (const auto activeIt = active.find(key); activeIt != active.end()) {
                            RetireSlot(activeIt->second);
                            active.erase(activeIt);
                        }
                        return true;
                    });
                    if (keysIt->second.empty()) {
                        actorKeys.erase(keysIt);
                    }
                }
            }
            // Also retire any matching keys outside actorKeys (e.g. from prior full sync with extraActors).
            for (auto it = active.lower_bound(Key{actor, {}, 0, 0}); it != active.end() && std::get<0>(it->first) == actor;) {
                if (!component || std::get<1>(it->first) == *component) {
                    RetireSlot(it->second);
                    it = active.erase(it);
                } else {
                    ++it;
                }
            }
            if (!component) {
                ReplaceActorResources(actor, {});
                dirtyActors.erase(actor);
                detachedActors.insert(actor);
            }
        }
        void OnActorAttached(Actor *actor) override
        {
            ++geometryRevision;
            const Uuid id = actor->GetUuid();
            detachedActors.erase(id);
            dirtyActors.insert(id);
            if (actor->GetComponent<EnvironmentComponent>() != nullptr)
                environmentActors.insert(id);
            if (actor->GetComponent<SkeletalMeshComponent>() != nullptr)
                skeletalActors.insert(id);
            if (actor->GetComponent<DirectLightComponent>() != nullptr)
                directLightActors.insert(id);
            if (!watches.contains(id)) {
                watches.emplace(id, std::make_unique<TransformWatch>(actor, geometryRevision, dirtyActors));
            }
        }
        void OnActorDetached(Actor *actor) override
        {
            Remove(actor->GetUuid());
            watches.erase(actor->GetUuid());
        }
        void OnSceneComponentChanged(ComponentBase &component, bool attached) override
        {
            ++geometryRevision;
            if (auto *actor = component.GetActor()) {
                const Uuid id   = actor->GetUuid();
                const Uuid type = component.GetTypeId();
                if (!attached) {
                    Remove(id, &type);
                } else {
                    if (type == TypeInfo<EnvironmentComponent>::RegisteredId())
                        environmentActors.insert(id);
                    else if (type == TypeInfo<SkeletalMeshComponent>::RegisteredId())
                        skeletalActors.insert(id);
                    else if (type == TypeInfo<DirectLightComponent>::RegisteredId())
                        directLightActors.insert(id);
                }
                dirtyActors.insert(id);
            }
        }
        void Bind(World *next)
        {
            if (world.Get() == next) {
                return;
            }
            if (world) {
                WorldEvent::DisConnect(world.Get(), this);
                Event<ISceneComponentEvent>::DisConnect(world.Get(), this);
            }
            snapshot.reset();
            retainedEnvironment.reset();
            environmentWorld = {};
            environmentActor = {};
            skeletal.clear();
            instancedBatches.clear();
            snapshotIndex.clear();
            instanceGenerations.clear();
            ++geometryRevision;
            watches.clear();
            for (const auto &[key, index] : active) {
                RetireSlot(index);
            }
            active.clear();
            actorKeys.clear();
            actorResources.clear();
            environmentResources.clear();
            resourceRefCounts.clear();
            zeroRefResources.clear();
            dirtyActors.clear();
            detachedActors.clear();
            skeletalActors.clear();
            directLightActors.clear();
            environmentActors.clear();
            fullSyncNeeded             = true;
            lastHasExtraActors         = false;
            lastHadLightProvider       = false;
            lastSyncedResourceRevision = 0;
            syncedWorldRuntimeId       = {};
            world                      = next;
            if (world) {
                syncedWorldRuntimeId = world->GetRuntimeId();
                WorldEvent::Connect(world.Get(), this);
                Event<ISceneComponentEvent>::Connect(world.Get(), this);
                for (const auto &actor : world->GetActors()) {
                    OnActorAttached(actor.get());
                }
            }
        }
        std::optional<RendererError> Upsert(FramePacket &packet, SceneId scene, const Key &key, CreateRenderEntity next)
        {
            if (!IsValidCreateRenderEntity(next)) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene component contains invalid render values"};
            }
            const auto found = active.find(key);
            if (found != active.end()) {
                auto      &slot              = slots[found->second];
                const bool transformChanged  = !std::equal(std::begin(slot.state.world.v), std::end(slot.state.world.v), std::begin(next.world.v));
                const bool visibilityChanged = slot.state.visibility != next.visibility;
                const bool meshChanged       = !SameMeshSemantics(slot.state.mesh, next.mesh);
                const bool skinningChanged   = slot.state.skinning != next.skinning;
                const bool instancesChanged  = slot.state.instances != next.instances;
                const bool lightChanged      = slot.state.light != next.light;
                if (!transformChanged && !visibilityChanged && !meshChanged && !skinningChanged && !instancesChanged && !lightChanged)
                    return {};
                if (slot.revision >= UINT64_MAX - 7) {
                    return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene binding revision exhausted"};
                }
                if (transformChanged) {
                    ++slot.revision;
                    slot.state.world = next.world;
                    packet.commands.emplace_back(SetRenderTransform{.id = slot.id, .world = next.world, .revision = slot.revision});
                }
                if (visibilityChanged) {
                    ++slot.revision;
                    slot.state.visibility = next.visibility;
                    packet.commands.emplace_back(SetRenderVisibility{.id = slot.id, .visibility = next.visibility, .revision = slot.revision});
                }
                if (meshChanged) {
                    ++slot.revision;
                    if (next.mesh) {
                        next.mesh->mesh.bindingRevision = next.mesh->material.bindingRevision = slot.revision + 1;
                        slot.state.mesh                                                      = next.mesh;
                        packet.commands.emplace_back(SetRenderMesh{.id = slot.id, .mesh = *next.mesh, .revision = slot.revision});
                    } else {
                        slot.state.mesh.reset();
                        packet.commands.emplace_back(RemoveRenderMesh{.id = slot.id, .revision = slot.revision});
                    }
                }
                if (skinningChanged) {
                    ++slot.revision;
                    if (next.skinning) {
                        slot.state.skinning = next.skinning;
                        packet.commands.emplace_back(SetRenderSkinning{.id = slot.id, .skinning = next.skinning, .revision = slot.revision});
                    } else {
                        slot.state.skinning.reset();
                        packet.commands.emplace_back(RemoveRenderSkinning{.id = slot.id, .revision = slot.revision});
                    }
                }
                if (instancesChanged) {
                    ++slot.revision;
                    if (next.instances) {
                        slot.state.instances = next.instances;
                        packet.commands.emplace_back(SetRenderInstances{.id = slot.id, .instances = next.instances, .revision = slot.revision});
                    } else {
                        slot.state.instances.reset();
                        packet.commands.emplace_back(RemoveRenderInstances{.id = slot.id, .revision = slot.revision});
                    }
                }
                if (lightChanged) {
                    ++slot.revision;
                    if (next.light) {
                        slot.state.light = next.light;
                        packet.commands.emplace_back(SetRenderLight{.id = slot.id, .light = *next.light, .revision = slot.revision});
                    } else {
                        slot.state.light.reset();
                        packet.commands.emplace_back(RemoveRenderLight{.id = slot.id, .revision = slot.revision});
                    }
                }
                return {};
            }
            size_t index = slots.size();
            while (!freeSlots.empty()) {
                const uint32_t candidate = freeSlots.back();
                freeSlots.pop_back();
                if (candidate < slots.size() && !slots[candidate].occupied && slots[candidate].id.entity.generation != UINT32_MAX) {
                    index = candidate;
                    break;
                }
            }
            if (index == slots.size()) {
                if (slots.size() >= UINT32_MAX) {
                    return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene bridge entity index space exhausted"};
                }
                slots.emplace_back();
            }
            auto &slot    = slots[index];
            slot.id       = {.scene = scene, .entity = {static_cast<uint32_t>(index), slot.id.entity.generation + 1}};
            slot.occupied = true;
            slot.retiring = slot.destroyQueued = false;
            slot.revision                      = 0;
            if (next.mesh) {
                next.mesh->mesh.bindingRevision = next.mesh->material.bindingRevision = 1;
            }
            next.id    = slot.id;
            slot.state = next;
            active.emplace(key, static_cast<uint32_t>(index));
            packet.commands.emplace_back(std::move(next));
            return {};
        }
        std::shared_ptr<const SceneMeshResources>
        ResolveSkeletal(Actor &actor, const Uuid &type, const SkeletalMeshComponentData &config, const Matrix4 &matrix, CreateRenderEntity &state)
        {
            auto &instance = skeletal[{actor.GetUuid(), type}];
            if (instance.config != config) {
                instance        = SkeletalInstance{};
                instance.config = config;
            }
            const auto resolved    = resources->ResolveSkeletal(config.mesh, config.material, config.skin, config.skeleton, info);
            bool       retained    = true;
            bool       posePending = false;
            if (const auto *error = std::get_if<RendererError>(&resolved)) {
                issues.push_back(*error);
            } else if (const auto *ready = std::get_if<std::shared_ptr<const SceneSkeletalResources>>(&resolved); ready && *ready) {
                const auto          &candidate = **ready;
                std::vector<Matrix4> models;
                std::vector<Matrix4> modelNormals;
                Uuid                 poseGeneration = instance.generation;
                uint64_t             poseRevision   = 1;
                bool                 valid          = candidate.binding && candidate.geometry && candidate.skeleton.asset == config.skeleton &&
                             candidate.binding->key.mesh == config.mesh && candidate.binding->key.skin == config.skin &&
                             candidate.binding->key.skeleton == config.skeleton &&
                             candidate.binding->key.skeletonGeneration == candidate.skeleton.generation &&
                             candidate.binding->key.skeletonRevision == candidate.skeleton.revision &&
                             candidate.binding->key.skeletonLayout == candidate.skeleton.layout;
                if (!valid) {
                    issues.push_back({RendererErrorCode::INVALID_ARGUMENT, "Skeletal source returned an incompatible resource tuple"});
                } else if (config.pose == SkeletalPoseMode::ReferencePose) {
                    models = candidate.referenceModels;
                } else if (config.pose == SkeletalPoseMode::SameActorAnimation || config.pose == SkeletalPoseMode::FollowActorPose) {
                    const auto *source = Interface<ISkeletalPoseSource>::Get()->GetApi();
                    Uuid        poseActorId = actor.GetUuid();
                    if (config.pose == SkeletalPoseMode::FollowActorPose) {
                        if (config.poseTargetActor) {
                            poseActorId = config.poseTargetActor;
                        } else if (auto *tr = actor.GetComponent<TransformComponent>(); tr && tr->GetParent() && tr->GetParent()->GetActor()) {
                            poseActorId = tr->GetParent()->GetActor()->GetUuid();
                        } else {
                            poseActorId = {};
                        }
                    }
                    if (!source) {
                        issues.push_back({RendererErrorCode::UNSUPPORTED, "Animated pose mode requires an animation pose provider"});
                        valid = false;
                    } else if (!poseActorId) {
                        issues.push_back({RendererErrorCode::INVALID_ARGUMENT, "FollowActorPose has no poseTargetActor or parent actor"});
                        valid = false;
                    } else {
                        const auto found   = source->Describe(world.Get(), poseActorId);
                        auto       pose    = source->Query(found.instance, candidate.skeleton);
                        const bool current = pose.instance.world == world.Get() && pose.instance.worldEpoch == world->GetRuntimeId() &&
                                             pose.instance.actor == poseActorId && pose.instance.generation;
                        posePending = current && pose.state == SkeletalPoseState::Pending;
                        valid       = current && pose.state == SkeletalPoseState::Ready && pose.skeleton == candidate.skeleton && pose.revision;
                        if (valid) {
                            models         = std::move(pose.models);
                            modelNormals   = std::move(pose.modelNormals);
                            poseGeneration = pose.instance.generation;
                            poseRevision   = pose.revision;
                            if (pose.retainedVersion) {
                                issues.push_back(
                                    {RendererErrorCode::INVALID_ARGUMENT, "Animation retains an older complete version: " + pose.diagnostic});
                            }
                        } else if (!posePending) {
                            issues.push_back({RendererErrorCode::INVALID_ARGUMENT,
                                              "Animation pose is unavailable or incompatible with the render rig: " + pose.diagnostic});
                        }
                    }
                } else {
                    valid = false;
                    issues.push_back({RendererErrorCode::INVALID_ARGUMENT, "Unknown skeletal pose mode"});
                }
                if (valid && !modelNormals.empty() &&
                    (modelNormals.size() != candidate.binding->targetBoneCount ||
                     !std::all_of(modelNormals.begin(), modelNormals.end(), ValidNormalMatrix))) {
                    valid = false;
                    issues.push_back(
                        {RendererErrorCode::INVALID_ARGUMENT, "Model normal transforms have invalid bone count or singular/nonfinite values"});
                }
                if (valid) {
                    if (instance.resources != *ready || !instance.skinning || instance.skinning->instanceGeneration != poseGeneration ||
                        instance.skinning->poseRevision != poseRevision) {
                        auto next                = std::make_shared<RenderSkinningData>();
                        next->binding            = candidate.binding->key;
                        next->worldEpoch         = world->GetRuntimeId();
                        next->instanceGeneration = poseGeneration;
                        next->poseRevision       = poseRevision;
                        std::vector<Matrix4> palette;
                        auto                 status = BuildSkinningPalette(*candidate.binding, models, palette);
                        if (status) {
                            status = BuildSkinnedBounds(candidate.slotBounds, palette, next->bounds);
                        }
                        if (status) {
                            next->matrices.reserve(palette.size() * 2);
                            for (size_t slot = 0; slot < palette.size(); ++slot) {
                                const auto &value  = palette[slot];
                                const auto  normal = modelNormals.empty() ? value.InverseTranspose()
                                                                          : modelNormals[candidate.binding->slotToBone[slot]] *
                                                                               candidate.binding->inverseBindMatrices[slot].InverseTranspose();
                                if (!ValidNormalMatrix(normal)) {
                                    status = {SkinError::InvalidData, "Skin normal transform is singular or overflowed"};
                                    break;
                                }
                                next->matrices.push_back(value);
                                next->matrices.push_back(normal);
                            }
                        }
                        if (status) {
                            instance.resources = *ready;
                            instance.skinning  = std::move(next);
                        } else {
                            valid = false;
                            issues.push_back({RendererErrorCode::INVALID_ARGUMENT, status.message});
                        }
                    }
                    if (valid) {
                        instance.world = matrix;
                        retained       = false;
                    }
                }
            }
            if (!instance.resources || !instance.skinning) {
                return {};
            }
            if (retained && !posePending) {
                issues.push_back({RendererErrorCode::INVALID_ARGUMENT, "Skeletal instance retains its previous complete resource and pose tuple"});
            }
            state.world    = instance.world;
            state.skinning = instance.skinning;
            return instance.resources->geometry;
        }
        struct ActorEvalResult {
            std::vector<Key>                   emittedKeys;
            std::set<ResourceId>               emittedResources;
            std::vector<SceneGeometryInstance> emittedGeometry;
            bool                               keepDirty = false;
        };
        void EvaluateActor(Actor           &actor,
                           bool             inWorld,
                           bool             collectGeometry,
                           FramePacket     &packet,
                           SceneId          scene,
                           ActorEvalResult &out)
        {
            const Uuid actorId = actor.GetUuid();
            const auto watch   = watches.find(actorId);
            const auto matrix  = watch != watches.end() ? watch->second->Read() : WorldMatrix(actor);
            const auto add     = [&](const Key &key, CreateRenderEntity next) {
                out.emittedKeys.push_back(key);
                if (const auto error = Upsert(packet, scene, key, std::move(next))) {
                    issues.push_back(*error);
                    out.keepDirty = true;
                    return false;
                }
                return true;
            };
            const auto recordPayload = [&](const RenderResourcePayload &payload) {
                const auto resId = ResourceKey(payload.resource);
                out.emittedResources.insert(resId);
                if (published.emplace(resId, payload.resource).second) {
                    packet.commands.emplace_back(ResourceCpuReady{payload});
                }
            };
            for (const auto &[type, component] : actor.GetComponents()) {
                const bool isStatic    = type == TypeInfo<StaticMeshComponent>::RegisteredId();
                const bool isInstanced = type == TypeInfo<InstancedStaticMeshComponent>::RegisteredId();
                const bool isSkeletal  = type == TypeInfo<SkeletalMeshComponent>::RegisteredId();
                const bool isLodGroup  = type == TypeInfo<LodGroupComponent>::RegisteredId();
                if (isStatic || isSkeletal) {
                    if (isSkeletal && inWorld) {
                        skeletalActors.insert(actorId);
                    }
                    const bool                       skinned = isSkeletal;
                    StaticMeshComponentData          data;
                    const SkeletalMeshComponentData *skinConfig = nullptr;
                    if (skinned) {
                        skinConfig = &static_cast<const SkeletalMeshComponent &>(*component).GetData();
                        data       = {skinConfig->mesh, skinConfig->material, skinConfig->castShadow, skinConfig->receiveShadow};
                    } else {
                        data = static_cast<const StaticMeshComponent &>(*component).GetData();
                    }
                    if (!data.mesh) {
                        continue;
                    }
                    SceneGeometryInstance *instance = nullptr;
                    if (collectGeometry && inWorld) {
                        instance            = &out.emittedGeometry.emplace_back();
                        instance->actor     = actorId;
                        instance->component = type;
                        auto identity       = instanceGenerations.find(instance->actor);
                        if (identity == instanceGenerations.end())
                            identity = instanceGenerations.emplace(instance->actor, ++nextInstanceGeneration).first;
                        instance->generation = identity->second;
                        instance->mesh       = data.mesh;
                        instance->material   = data.material;
                        instance->world      = matrix;
                    }
                    CreateRenderEntity  skeletalState;
                    SceneResourceResult result;
                    if (skinned) {
                        result = ResolveSkeletal(actor, type, *skinConfig, matrix, skeletalState);
                    } else {
                        result = resources->ResolveMesh(data.mesh, data.material, info);
                    }
                    if (instance) {
                        instance->bounds = skinned && skeletalState.skinning
                                               ? std::optional<AABB>{skeletalState.skinning->bounds}
                                               : resources->MeshBounds(data.mesh);
                        if (skinned) {
                            instance->state      = SceneGeometryState::UNSUPPORTED;
                            instance->message    = "Skeletal geometry supports bounds only; exact picking and highlight are unsupported";
                            instance->selectable = false;
                            instance->occluder   = false;
                            instance->world      = skeletalState.world;
                        }
                    }
                    if (const auto *error = std::get_if<RendererError>(&result)) {
                        issues.push_back(*error);
                        out.keepDirty = true;
                        if (instance) {
                            instance->state =
                                error->code == RendererErrorCode::UNSUPPORTED ? SceneGeometryState::UNSUPPORTED : SceneGeometryState::ERROR;
                            instance->message = error->message;
                        }
                        continue;
                    }
                    const auto *ready = std::get_if<std::shared_ptr<const SceneMeshResources>>(&result);
                    if ((ready == nullptr) || !*ready) {
                        out.keepDirty = true;
                        continue;
                    }
                    if (instance) {
                        instance->state   = SceneGeometryState::ERROR;
                        instance->message = "Scene resources failed validation";
                    }
                    if ((*ready)->parts.size() > 8192 || (*ready)->payloads.size() > 8193) {
                        issues.push_back({.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene mesh part budget exceeded"});
                        out.keepDirty = true;
                        continue;
                    }
                    const auto validBinding = [&](const auto &binding) {
                        return binding.resource.product && binding.resource.revision && binding.resource.deviceEpoch == info.deviceEpoch &&
                               std::any_of((*ready)->payloads.begin(), (*ready)->payloads.end(),
                                           [&](const auto &payload) { return payload && payload->resource == binding.resource; });
                    };
                    if (std::any_of((*ready)->parts.begin(), (*ready)->parts.end(),
                                    [&](const auto &part) { return !validBinding(part.mesh) || !validBinding(part.material); })) {
                        issues.push_back({.code    = RendererErrorCode::INVALID_ARGUMENT,
                                          .message = "Scene source returned missing or stale resource versions"});
                        out.keepDirty = true;
                        continue;
                    }
                    if (instance) {
                        instance->state     = skinned ? SceneGeometryState::UNSUPPORTED : SceneGeometryState::READY;
                        instance->resources = *ready;
                        if (!skinned) {
                            instance->message.clear();
                        } else {
                            instance->message = "Skeletal geometry supports bounds only; exact picking and highlight are unsupported";
                        }
                    }
                    for (const auto &payload : (*ready)->payloads) {
                        if (payload) {
                            recordPayload(*payload);
                        }
                    }
                    for (const auto &part : (*ready)->parts) {
                        CreateRenderEntity next = skinned ? skeletalState : CreateRenderEntity{};
                        if (!skinned) {
                            next.world = matrix;
                        }
                        next.mesh = RenderMeshDesc{.mesh          = part.mesh,
                                                   .material      = part.material,
                                                   .subMesh       = part.part,
                                                   .castShadow    = data.castShadow,
                                                   .receiveShadow = data.receiveShadow};
                        if (!add({actorId, type, part.part, 0}, std::move(next)) && instance) {
                            instance->state   = SceneGeometryState::ERROR;
                            instance->message = issues.back().message;
                        }
                    }
                } else if (isLodGroup) {
                    const auto &lodComp = static_cast<const LodGroupComponent &>(*component);
                    const auto &lodData = lodComp.GetData();
                    if (!lodData.lodGroup) {
                        continue;
                    }
                    if (!lodComp.IsLodGroupLoaded()) {
                        out.keepDirty = true;
                        continue;
                    }
                    const auto *asset = lodComp.GetLodGroupAsset();
                    if (!asset || asset->Data().levels.empty()) {
                        continue;
                    }
                    struct ResolvedLodLevel {
                        uint32_t                                  levelIndex = 0;
                        float                                     screenSize = 1.f;
                        Uuid                                      meshId;
                        std::shared_ptr<const SceneMeshResources> resources;
                    };
                    std::vector<ResolvedLodLevel> resolvedLevels;
                    resolvedLevels.reserve(asset->Data().levels.size());
                    float                  worldRadius = 1.f;
                    bool                   hasRadius   = false;
                    SceneGeometryInstance *instance    = nullptr;
                    if (collectGeometry && inWorld && asset->Data().levels.front().mesh) {
                        instance            = &out.emittedGeometry.emplace_back();
                        instance->actor     = actorId;
                        instance->component = type;
                        auto identity       = instanceGenerations.find(instance->actor);
                        if (identity == instanceGenerations.end())
                            identity = instanceGenerations.emplace(instance->actor, ++nextInstanceGeneration).first;
                        instance->generation = identity->second;
                        instance->mesh       = asset->Data().levels.front().mesh;
                        instance->world      = matrix;
                    }
                    const float scale = MaxAxisScale(matrix);
                    for (uint32_t levelIdx = 0; levelIdx < static_cast<uint32_t>(asset->Data().levels.size()); ++levelIdx) {
                        const auto &level = asset->Data().levels[levelIdx];
                        if (!level.mesh)
                            continue;
                        auto result = resources->ResolveMesh(level.mesh, {}, info);
                        if (levelIdx == 0 && instance) {
                            instance->bounds = resources->MeshBounds(level.mesh);
                        }
                        if (!hasRadius) {
                            if (const auto bounds = resources->MeshBounds(level.mesh)) {
                                const Vector3 ext = (bounds->max - bounds->min) * 0.5f;
                                const float   r   = std::sqrt(ext.x * ext.x + ext.y * ext.y + ext.z * ext.z) * scale;
                                if (std::isfinite(r) && r > 0.f) {
                                    worldRadius = r;
                                    hasRadius   = true;
                                }
                            }
                        }
                        if (const auto *error = std::get_if<RendererError>(&result)) {
                            issues.push_back(*error);
                            out.keepDirty = true;
                            if (levelIdx == 0 && instance) {
                                instance->state =
                                    error->code == RendererErrorCode::UNSUPPORTED ? SceneGeometryState::UNSUPPORTED : SceneGeometryState::ERROR;
                                instance->message = error->message;
                            }
                            continue;
                        }
                        const auto *ready = std::get_if<std::shared_ptr<const SceneMeshResources>>(&result);
                        if ((ready == nullptr) || !*ready) {
                            out.keepDirty = true;
                            continue;
                        }
                        if ((*ready)->parts.size() > 8192 || (*ready)->payloads.size() > 8193) {
                            issues.push_back({.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene mesh part budget exceeded"});
                            out.keepDirty = true;
                            continue;
                        }
                        const auto validBinding = [&](const auto &binding) {
                            return binding.resource.product && binding.resource.revision && binding.resource.deviceEpoch == info.deviceEpoch &&
                                   std::any_of((*ready)->payloads.begin(), (*ready)->payloads.end(),
                                               [&](const auto &payload) { return payload && payload->resource == binding.resource; });
                        };
                        if (std::any_of((*ready)->parts.begin(), (*ready)->parts.end(),
                                        [&](const auto &part) { return !validBinding(part.mesh) || !validBinding(part.material); })) {
                            issues.push_back({.code    = RendererErrorCode::INVALID_ARGUMENT,
                                              .message = "Scene source returned missing or stale resource versions"});
                            out.keepDirty = true;
                            continue;
                        }
                        if (levelIdx == 0 && instance) {
                            instance->state     = SceneGeometryState::READY;
                            instance->resources = *ready;
                            instance->message.clear();
                        }
                        resolvedLevels.push_back({levelIdx, level.screenSize, level.mesh, *ready});
                    }
                    // Convert descending screenSize thresholds into monotonic [minDist, maxDist) bands matching LodGroup::SelectLod.
                    std::vector<float> transitions(resolvedLevels.size(), 0.f);
                    for (size_t k = 1; k < resolvedLevels.size(); ++k) {
                        const float screenSize = std::max(1e-4f, resolvedLevels[k].screenSize);
                        const float dist       = std::max(1.f, worldRadius / screenSize);
                        transitions[k]         = std::max(transitions[k - 1] + 1e-3f, dist);
                    }
                    for (size_t k = 0; k < resolvedLevels.size(); ++k) {
                        const auto &resolved = resolvedLevels[k];
                        const float minDist  = transitions[k];
                        const float maxDist  = (k + 1 < resolvedLevels.size()) ? transitions[k + 1] : 0.f;
                        for (const auto &payload : resolved.resources->payloads) {
                            if (payload) {
                                recordPayload(*payload);
                            }
                        }
                        for (const auto &part : resolved.resources->parts) {
                            CreateRenderEntity next;
                            next.world                      = matrix;
                            next.visibility.minDrawDistance = minDist;
                            next.visibility.maxDrawDistance = maxDist;
                            next.mesh                       = RenderMeshDesc{.mesh          = part.mesh,
                                                                             .material      = part.material,
                                                                             .subMesh       = part.part,
                                                                             .castShadow    = lodData.castShadow,
                                                                             .receiveShadow = lodData.receiveShadow};
                            if (!add({actorId, type, part.part, resolved.levelIndex}, std::move(next)) && resolved.levelIndex == 0 && instance) {
                                instance->state   = SceneGeometryState::ERROR;
                                instance->message = issues.back().message;
                            }
                        }
                    }
                } else if (isInstanced) {
                    const auto &instData = static_cast<const InstancedStaticMeshComponent &>(*component).GetData();
                    if (!instData.mesh || instData.transforms.empty())
                        continue;
                    auto result = resources->ResolveInstancedMesh(instData.mesh, instData.material, info);
                    if (const auto *error = std::get_if<RendererError>(&result)) {
                        issues.push_back(*error);
                        out.keepDirty = true;
                        continue;
                    }
                    const auto *ready = std::get_if<std::shared_ptr<const SceneMeshResources>>(&result);
                    if ((ready == nullptr) || !*ready) {
                        out.keepDirty = true;
                        continue;
                    }
                    if ((*ready)->parts.size() > 8192 || (*ready)->payloads.size() > 8193) {
                        issues.push_back({.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene mesh part budget exceeded"});
                        out.keepDirty = true;
                        continue;
                    }
                    const auto validBinding = [&](const auto &binding) {
                        return binding.resource.product && binding.resource.revision && binding.resource.deviceEpoch == info.deviceEpoch &&
                               std::any_of((*ready)->payloads.begin(), (*ready)->payloads.end(),
                                           [&](const auto &payload) { return payload && payload->resource == binding.resource; });
                    };
                    if (std::any_of((*ready)->parts.begin(), (*ready)->parts.end(),
                                    [&](const auto &part) { return !validBinding(part.mesh) || !validBinding(part.material); })) {
                        issues.push_back({.code    = RendererErrorCode::INVALID_ARGUMENT,
                                          .message = "Scene source returned missing or stale resource versions"});
                        out.keepDirty = true;
                        continue;
                    }
                    const auto batchKey  = std::pair{actorId, type};
                    auto      &cached    = instancedBatches[batchKey];
                    const bool unchanged = cached && cached->transforms.size() == instData.transforms.size() &&
                                           std::equal(cached->transforms.begin(), cached->transforms.end(), instData.transforms.begin(),
                                                      [](const Matrix4 &a, const Matrix4 &b) {
                                                          return std::equal(std::begin(a.v), std::end(a.v), std::begin(b.v));
                                                      });
                    if (!unchanged) {
                        auto nextBatch        = std::make_shared<RenderInstanceData>();
                        nextBatch->revision   = ++nextInstanceBatchRevision;
                        nextBatch->transforms = instData.transforms;
                        cached                = std::move(nextBatch);
                    }
                    for (const auto &payload : (*ready)->payloads) {
                        if (payload) {
                            recordPayload(*payload);
                        }
                    }
                    for (const auto &part : (*ready)->parts) {
                        CreateRenderEntity next;
                        next.world                      = matrix;
                        next.visibility.minDrawDistance = instData.minDrawDistance;
                        next.visibility.maxDrawDistance = instData.maxDrawDistance;
                        next.mesh                       = RenderMeshDesc{.mesh          = part.mesh,
                                                                         .material      = part.material,
                                                                         .subMesh       = part.part,
                                                                         .castShadow    = instData.castShadow,
                                                                         .receiveShadow = instData.receiveShadow};
                        next.instances                  = cached;
                        add({actorId, type, part.part, 0}, std::move(next));
                    }
                } else {
                    CreateRenderEntity next;
                    next.world           = matrix;
                    next.visibility.tags = 0;
                    RenderLightDesc light;
                    if (type == TypeInfo<PointLightComponent>::RegisteredId()) {
                        const auto &data = static_cast<const PointLightComponent &>(*component).GetData();
                        light.color      = data.color;
                        light.intensity  = data.intensity;
                        light.unit       = data.unit;
                        light.range      = data.range;
                    } else if (type == TypeInfo<DirectLightComponent>::RegisteredId()) {
                        if (inWorld) {
                            directLightActors.insert(actorId);
                        }
                        const auto &data               = static_cast<const DirectLightComponent &>(*component).GetData();
                        light.color                    = data.color;
                        light.intensity                = data.intensity;
                        light.unit                     = data.unit;
                        light.kind                     = RenderLightKind::DIRECTIONAL;
                        light.castShadow               = data.castShadow;
                        light.shadowDistance           = data.shadowDistance;
                        light.shadowCascadeCount       = data.shadowCascadeCount;
                        light.shadowResolution         = data.shadowResolution;
                        light.shadowSplitLambda        = data.shadowSplitLambda;
                        light.shadowTransitionFraction = data.shadowTransitionFraction;
                        light.shadowFadeFraction       = data.shadowFadeFraction;
                        light.shadowDepthBias          = data.shadowDepthBias;
                        light.shadowSlopeBias          = data.shadowSlopeBias;
                        light.shadowNormalBias         = data.shadowNormalBias;
                    } else if (type == TypeInfo<SpotLightComponent>::RegisteredId()) {
                        const auto &data     = static_cast<const SpotLightComponent &>(*component).GetData();
                        light.color          = data.color;
                        light.intensity      = data.intensity;
                        light.unit           = data.unit;
                        light.range          = data.range;
                        light.kind           = RenderLightKind::SPOT;
                        light.innerConeAngle = data.innerConeAngle;
                        light.outerConeAngle = data.outerConeAngle;
                    } else {
                        if (inWorld && type == TypeInfo<EnvironmentComponent>::RegisteredId()) {
                            environmentActors.insert(actorId);
                        }
                        continue;
                    }
                    light.direction = Direction(matrix);
                    if (light.kind == RenderLightKind::DIRECTIONAL) {
                        if (auto *provider = Interface<ISceneLightInputProvider>::Get()->GetApi()) {
                            auto input = provider->Evaluate(world->GetRuntimeId(), actorId, light);
                            if (const auto *error = std::get_if<RendererError>(&input)) {
                                issues.push_back(*error);
                                out.emittedKeys.push_back({actorId, type, 0, 0});
                                out.keepDirty = true;
                                continue;
                            }
                            if (const auto &overrideValue = std::get<std::optional<RenderLightDesc>>(input))
                                light = *overrideValue;
                        }
                    }
                    next.light = light;
                    add({actorId, type, 0, 0}, std::move(next));
                }
            }
        }
        void EvaluateEnvironment(FramePacket &packet, ViewportId output)
        {
            std::set<ResourceId> nextEnvResources;
            if (world && output.IsValid()) {
                if (environmentWorld != world->GetRuntimeId()) {
                    retainedEnvironment.reset();
                    environmentWorld = world->GetRuntimeId();
                    environmentActor = {};
                }
                const EnvironmentComponent *environment = nullptr;
                uint32_t                    count       = 0;
                Uuid                        actorId;
                bool                        retainedOwnerPresent = false;
                for (auto it = environmentActors.begin(); it != environmentActors.end();) {
                    auto       *actor     = world->GetActorByUuid(*it);
                    const auto *component = actor ? actor->GetComponent<EnvironmentComponent>() : nullptr;
                    if (!component) {
                        it = environmentActors.erase(it);
                        continue;
                    }
                    environment = component;
                    actorId     = actor->GetUuid();
                    retainedOwnerPresent |= actorId == environmentActor;
                    ++count;
                    ++it;
                }
                if (!retainedOwnerPresent)
                    retainedEnvironment.reset();
                const auto makeViewSettings = [](const EnvironmentData &data) {
                    return SceneViewSettings{.hdr                          = data.hdr ? 1u : 0u,
                                             .exposure                     = data.exposure,
                                             .environmentIntensity         = data.enabled ? data.intensity : 0.f,
                                             .exposureMode                 = data.exposureMode,
                                             .lensTransmittance            = data.lensTransmittance,
                                             .toneMap                      = data.toneMap,
                                             .atmosphereMultipleScattering = data.atmosphereMultipleScattering ? 1u : 0u,
                                             .cloudMultipleScattering      = data.cloudMultipleScattering ? 1u : 0u,
                                             .groundAlbedo                 = data.groundAlbedo,
                                             .environmentEnabled           = data.enabled ? 1u : 0u,
                                             .gi                           = data.gi,
                                             .tsaa                         = data.tsaa,
                                             .bloom                        = data.bloom};
                };
                if (count > 1) {
                    issues.push_back({.code = RendererErrorCode::INVALID_ARGUMENT, .message = "World requires at most one environment component"});
                } else if (environment != nullptr) {
                    const auto             &data         = environment->GetData();
                    const SceneViewSettings viewSettings = makeViewSettings(data);
                    if (const auto exposureIssue = ValidateSceneExposure(viewSettings)) {
                        issues.push_back(*exposureIssue);
                    } else if (const auto giIssue = ValidateSceneGi(data.gi)) {
                        issues.push_back(*giIssue);
                    } else if (const auto postIssue = ValidateScenePostProcessSettings(data.postProcess)) {
                        issues.push_back(*postIssue);
                    } else if (!std::isfinite(data.intensity) || data.intensity < 0.f || data.intensity > 64.f) {
                        issues.push_back({.code    = RendererErrorCode::INVALID_ARGUMENT,
                                          .message = "Environment intensity must be finite and between 0 and 64"});
                    } else {
                        retainedEnvironment = data;
                        environmentActor    = actorId;
                    }
                }
                if (retainedEnvironment) {
                    const auto             &data         = *retainedEnvironment;
                    const SceneViewSettings viewSettings = makeViewSettings(data);
                    const std::array        ids{data.diffuseIrradiance, data.specularEnvironment, data.brdfIntegration};
                    SceneEnvironmentInputs  images;
                    for (size_t i = 0; i < ids.size(); ++i) {
                        if (!data.enabled || !ids[i]) {
                            continue;
                        }
                        const auto result = resources->ResolveImage(ids[i], info);
                        if (const auto *error = std::get_if<RendererError>(&result)) {
                            issues.push_back(*error);
                            continue;
                        }
                        const auto *ready = std::get_if<std::shared_ptr<const RenderResourcePayload>>(&result);
                        if ((ready == nullptr) || !*ready) {
                            continue;
                        }
                        const auto &payload = **ready;
                        if (!payload.resource.product || (payload.resource.revision == 0u) || payload.resource.deviceEpoch != info.deviceEpoch ||
                            !payload.metadata.image || payload.metadata.image->arrayLayers != 1 ||
                            RenderImageByteSize(*payload.metadata.image) != payload.bytes.size()) {
                            issues.push_back(
                                {.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Environment source returned an invalid image version"});
                            continue;
                        }
                        images[i]        = payload.resource;
                        const auto resId = ResourceKey(payload.resource);
                        nextEnvResources.insert(resId);
                        if (published.emplace(resId, payload.resource).second) {
                            packet.commands.emplace_back(ResourceCpuReady{payload});
                        }
                    }
                    packet.extensions.push_back(SceneViewInput(Name("aurora.scene"), output, viewSettings, images));
                    if (data.hdr && data.postProcess.AnyEnabled()) {
                        packet.extensions.push_back(ScenePostProcessInput(Name("aurora.scene"), output, data.postProcess));
                    }
                }
            }
            ReplaceEnvironmentResources(std::move(nextEnvResources));
        }
        void FlushPendingDestroys(FramePacket &packet)
        {
            for (const uint32_t idx : pendingDestroySlots) {
                if (idx < slots.size()) {
                    auto &slot = slots[idx];
                    if (slot.occupied && slot.retiring && !slot.destroyQueued) {
                        packet.commands.emplace_back(DestroyRenderEntity{slot.id});
                        slot.destroyQueued = true;
                    }
                }
            }
            pendingDestroySlots.clear();
        }
        void FlushZeroRefResources(FramePacket &packet)
        {
            for (const auto &resId : zeroRefResources) {
                if (resourceRefCounts.contains(resId)) {
                    continue;
                }
                if (const auto it = published.find(resId); it != published.end()) {
                    packet.releasedResources.push_back(it->second);
                    published.erase(it);
                }
            }
            zeroRefResources.clear();
        }
        std::optional<RendererError> Append(FramePacket &packet, SceneId scene, ViewportId output, std::span<Actor *const> extraActors)
        {
            issues.clear();
            lastEvaluatedActorCount = 0;
            if (!scene.IsValid() || (packet.sequence == 0u) || (info.deviceEpoch == 0u) || !resources) {
                return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                     .message = "Scene bridge requires a scene, packet sequence and resource source"};
            }
            if (boundScene.IsValid() && boundScene != scene) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene bridge cannot change renderer scene while alive"};
            }
            boundScene = scene;

            const uint64_t sourceRevision   = resources->Revision();
            const bool     hasExtraActors   = !extraActors.empty();
            const bool     hasLightProvider = Interface<ISceneLightInputProvider>::Get()->GetApi() != nullptr;
            const bool     worldReset       = world && world->GetRuntimeId() != syncedWorldRuntimeId;
            if (worldReset) {
                syncedWorldRuntimeId = world->GetRuntimeId();
            }
            const bool doFullSync = fullSyncNeeded || worldReset || hasExtraActors || lastHasExtraActors ||
                                    sourceRevision != lastSyncedResourceRevision || snapshotsEnabled != lastSnapshotsEnabled ||
                                    (snapshotsEnabled && !snapshot);

            if (doFullSync) {
                auto geometry = snapshotsEnabled ? std::make_shared<SceneGeometrySnapshot>() : nullptr;
                std::set<Key> seen;
                actorKeys.clear();
                actorResources.clear();
                environmentResources.clear();
                resourceRefCounts.clear();
                zeroRefResources.clear();
                skeletalActors.clear();
                directLightActors.clear();
                environmentActors.clear();
                std::set<Uuid> nextDirtyActors;

                if (world) {
                    const auto &worldActors = world->GetActors();
                    for (size_t index = 0; index < worldActors.size() + extraActors.size(); ++index) {
                        const bool inWorld = index < worldActors.size();
                        auto      *actor   = inWorld ? worldActors[index].get() : extraActors[index - worldActors.size()];
                        if (!actor)
                            return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene bridge requires a valid extra actor"};
                        ++lastEvaluatedActorCount;
                        ActorEvalResult eval;
                        EvaluateActor(*actor, inWorld, geometry != nullptr, packet, scene, eval);
                        for (const auto &key : eval.emittedKeys) {
                            seen.insert(key);
                        }
                        if (inWorld) {
                            const Uuid actorId = actor->GetUuid();
                            if (!eval.emittedKeys.empty()) {
                                actorKeys.emplace(actorId, std::move(eval.emittedKeys));
                            }
                            if (!eval.emittedResources.empty()) {
                                for (const auto &resId : eval.emittedResources) {
                                    ++resourceRefCounts[resId];
                                }
                                actorResources.emplace(actorId, std::move(eval.emittedResources));
                            }
                            if (eval.keepDirty) {
                                nextDirtyActors.insert(actorId);
                            }
                            if (geometry) {
                                for (auto &inst : eval.emittedGeometry) {
                                    geometry->instances.push_back(std::move(inst));
                                }
                            }
                        } else {
                            for (const auto &resId : eval.emittedResources) {
                                ++resourceRefCounts[resId];
                            }
                        }
                    }
                }
                if (geometry) {
                    bool                     semanticChanged = !snapshot || sourceRevision != resourceRevision;
                    std::map<Uuid, uint32_t> nextIndex;
                    for (uint32_t i = 0; i < geometry->instances.size(); ++i) {
                        auto &current = geometry->instances[i];
                        nextIndex.emplace(current.actor, i);
                        const auto found = snapshotIndex.find(current.actor);
                        if (!snapshot || found == snapshotIndex.end()) {
                            geometry->changed.push_back(i);
                            semanticChanged = true;
                            continue;
                        }
                        const auto diff = DiffGeometryInstance(snapshot->instances[found->second], current);
                        if (diff.Any())
                            geometry->changed.push_back(i);
                        semanticChanged |= diff.Semantic();
                    }
                    for (const auto &[actor, index] : snapshotIndex)
                        if (!nextIndex.contains(actor)) {
                            geometry->removed.push_back(actor);
                            semanticChanged = true;
                        }
                    if (semanticChanged)
                        ++geometryRevision;
                    resourceRevision   = sourceRevision;
                    geometry->revision = geometryRevision;
                    if (!snapshot || semanticChanged || !geometry->changed.empty() || !geometry->removed.empty() ||
                        snapshot->revision != geometryRevision) {
                        geometry->baseVersion = snapshot ? snapshot->version : 0;
                        geometry->version     = ++snapshotVersion;
                        snapshot              = std::move(geometry);
                        snapshotIndex         = std::move(nextIndex);
                    }
                }
                EvaluateEnvironment(packet, output);
                std::erase_if(active, [&](const auto &item) {
                    if (seen.contains(item.first)) {
                        return false;
                    }
                    RetireSlot(item.second);
                    return true;
                });
                FlushPendingDestroys(packet);
                std::erase_if(published, [&](const auto &item) {
                    if (resourceRefCounts.contains(item.first)) {
                        return false;
                    }
                    packet.releasedResources.push_back(item.second);
                    return true;
                });
                zeroRefResources.clear();
                dirtyActors                = std::move(nextDirtyActors);
                detachedActors.clear();
                fullSyncNeeded             = false;
                lastHasExtraActors         = hasExtraActors;
                lastSnapshotsEnabled       = snapshotsEnabled;
                lastHadLightProvider       = hasLightProvider;
                lastSyncedResourceRevision = sourceRevision;
                return {};
            }

            // Incremental O(N_dirty) path: only evaluate dirty, skeletal, or provider-driven directional light actors.
            std::set<Uuid> toEvaluate = std::move(dirtyActors);
            dirtyActors.clear();
            for (const auto &id : skeletalActors) {
                toEvaluate.insert(id);
            }
            if (hasLightProvider || lastHadLightProvider) {
                for (const auto &id : directLightActors) {
                    toEvaluate.insert(id);
                }
            }
            std::set<Uuid> removedFromSnapshot = std::move(detachedActors);
            detachedActors.clear();

            std::set<Uuid>                                    nextDirtyActors;
            std::map<Uuid, std::optional<SceneGeometryInstance>> updatedGeometry;
            bool                                              forceSnapshotRebuild = false;

            if (world) {
                for (const auto &actorId : toEvaluate) {
                    Actor *actor = world->GetActorByUuid(actorId);
                    if (!actor) {
                        removedFromSnapshot.insert(actorId);
                        continue;
                    }
                    ++lastEvaluatedActorCount;
                    ActorEvalResult eval;
                    EvaluateActor(*actor, true, snapshotsEnabled, packet, scene, eval);
                    if (eval.keepDirty) {
                        nextDirtyActors.insert(actorId);
                    }
                    // Reconcile RenderEntity keys for this actor.
                    if (const auto prevKeysIt = actorKeys.find(actorId); prevKeysIt != actorKeys.end()) {
                        for (const auto &oldKey : prevKeysIt->second) {
                            if (std::ranges::find(eval.emittedKeys, oldKey) == eval.emittedKeys.end()) {
                                if (const auto activeIt = active.find(oldKey); activeIt != active.end()) {
                                    RetireSlot(activeIt->second);
                                    active.erase(activeIt);
                                }
                            }
                        }
                    }
                    if (eval.emittedKeys.empty()) {
                        actorKeys.erase(actorId);
                    } else {
                        actorKeys[actorId] = std::move(eval.emittedKeys);
                    }
                    ReplaceActorResources(actorId, std::move(eval.emittedResources));

                    if (snapshotsEnabled) {
                        if (eval.emittedGeometry.size() > 1u) {
                            forceSnapshotRebuild = true;
                        } else if (eval.emittedGeometry.size() == 1u) {
                            updatedGeometry.emplace(actorId, std::move(eval.emittedGeometry.front()));
                        } else {
                            updatedGeometry.emplace(actorId, std::nullopt);
                        }
                    }
                }
            }

            if (snapshotsEnabled && snapshot) {
                if (forceSnapshotRebuild) {
                    fullSyncNeeded = true;
                } else {
                    std::vector<Uuid>                  removals;
                    std::vector<SceneGeometryInstance> additions;
                    std::vector<std::pair<uint32_t, SceneGeometryInstance>> modifications;
                    bool                               semanticChanged = false;

                    for (const auto &actorId : removedFromSnapshot) {
                        if (snapshotIndex.contains(actorId)) {
                            removals.push_back(actorId);
                            semanticChanged = true;
                        }
                    }
                    for (auto &[actorId, maybeInst] : updatedGeometry) {
                        const auto found = snapshotIndex.find(actorId);
                        if (!maybeInst) {
                            if (found != snapshotIndex.end()) {
                                removals.push_back(actorId);
                                semanticChanged = true;
                            }
                            continue;
                        }
                        if (found == snapshotIndex.end()) {
                            additions.push_back(std::move(*maybeInst));
                            semanticChanged = true;
                        } else {
                            auto &current = *maybeInst;
                            const auto diff = DiffGeometryInstance(snapshot->instances[found->second], current);
                            if (diff.Any()) {
                                modifications.emplace_back(found->second, std::move(current));
                                semanticChanged |= diff.Semantic();
                            }
                        }
                    }
                    if (semanticChanged) {
                        ++geometryRevision;
                    }
                    resourceRevision = sourceRevision;
                    if (semanticChanged || !removals.empty() || !additions.empty() || !modifications.empty() ||
                        snapshot->revision != geometryRevision) {
                        auto nextSnapshot        = std::make_shared<SceneGeometrySnapshot>();
                        nextSnapshot->instances  = snapshot->instances;
                        nextSnapshot->revision   = geometryRevision;
                        nextSnapshot->baseVersion = snapshot->version;
                        nextSnapshot->version    = ++snapshotVersion;
                        // Apply modifications before removals so indices from snapshotIndex remain valid;
                        // track modified actor UUIDs to emit final indices after swap-and-pop removals.
                        std::vector<Uuid> changedActors;
                        changedActors.reserve(modifications.size() + additions.size());
                        for (auto &[idx, inst] : modifications) {
                            changedActors.push_back(inst.actor);
                            nextSnapshot->instances[idx] = std::move(inst);
                        }
                        for (const auto &actorId : removals) {
                            const auto it = snapshotIndex.find(actorId);
                            if (it == snapshotIndex.end()) {
                                continue;
                            }
                            const uint32_t idx     = it->second;
                            const uint32_t lastIdx = static_cast<uint32_t>(nextSnapshot->instances.size() - 1);
                            if (idx != lastIdx) {
                                const Uuid movedActor        = nextSnapshot->instances[lastIdx].actor;
                                nextSnapshot->instances[idx] = std::move(nextSnapshot->instances[lastIdx]);
                                snapshotIndex[movedActor]    = idx;
                            }
                            nextSnapshot->instances.pop_back();
                            snapshotIndex.erase(it);
                            nextSnapshot->removed.push_back(actorId);
                        }
                        for (auto &inst : additions) {
                            const uint32_t idx = static_cast<uint32_t>(nextSnapshot->instances.size());
                            changedActors.push_back(inst.actor);
                            snapshotIndex.emplace(inst.actor, idx);
                            nextSnapshot->instances.push_back(std::move(inst));
                        }
                        for (const auto &actorId : changedActors) {
                            if (const auto it = snapshotIndex.find(actorId); it != snapshotIndex.end()) {
                                nextSnapshot->changed.push_back(it->second);
                            }
                        }
                        snapshot = std::move(nextSnapshot);
                    }
                }
            }

            EvaluateEnvironment(packet, output);
            FlushPendingDestroys(packet);
            FlushZeroRefResources(packet);
            dirtyActors                = std::move(nextDirtyActors);
            lastHasExtraActors         = hasExtraActors;
            lastSnapshotsEnabled       = snapshotsEnabled;
            lastHadLightProvider       = hasLightProvider;
            lastSyncedResourceRevision = sourceRevision;
            return {};
        }
        RendererInfo                                    info;
        std::shared_ptr<ISceneResourceSource>           resources;
        WorldPtr                                        world;
        std::optional<EnvironmentData>                  retainedEnvironment;
        Uuid                                            environmentWorld, environmentActor;
        bool                                            snapshotsEnabled = false;
        uint64_t                                        geometryRevision = 0, resourceRevision = 0;
        std::shared_ptr<const SceneGeometrySnapshot>    snapshot;
        std::map<Uuid, uint32_t>                        snapshotIndex;
        std::map<Uuid, uint64_t>                        instanceGenerations;
        uint64_t                                        snapshotVersion = 0, nextInstanceGeneration = 0;
        SceneId                                         boundScene;
        std::map<Uuid, std::unique_ptr<TransformWatch>> watches;
        std::map<Key, uint32_t>                         active;
        std::vector<Slot>                               slots;
        std::vector<uint32_t>                           freeSlots;
        std::vector<uint32_t>                           pendingDestroySlots;
        std::map<ResourceId, RenderResourceKey>         published;
        std::map<Uuid, std::vector<Key>>                actorKeys;
        std::map<Uuid, std::set<ResourceId>>            actorResources;
        std::set<ResourceId>                            environmentResources;
        std::map<ResourceId, uint32_t>                  resourceRefCounts;
        std::set<ResourceId>                            zeroRefResources;
        std::set<Uuid>                                  dirtyActors;
        std::set<Uuid>                                  detachedActors;
        std::set<Uuid>                                  skeletalActors;
        std::set<Uuid>                                  directLightActors;
        std::set<Uuid>                                  environmentActors;
        bool                                            fullSyncNeeded             = true;
        bool                                            lastHasExtraActors         = false;
        bool                                            lastSnapshotsEnabled       = false;
        bool                                            lastHadLightProvider       = false;
        uint64_t                                        lastSyncedResourceRevision = 0;
        uint64_t                                        lastEvaluatedActorCount    = 0;
        Uuid                                            syncedWorldRuntimeId;
        std::vector<RendererError>                      issues;
    };

    RenderSceneBridge::RenderSceneBridge(RendererInfo info, std::shared_ptr<ISceneResourceSource> resources)
        : impl(std::make_unique<Impl>(info, std::move(resources)))
    {
    }
    RenderSceneBridge::~RenderSceneBridge() = default;
    void RenderSceneBridge::SetWorld(World *world)
    {
        impl->Bind(world);
    }
    void RenderSceneBridge::EnableGeometrySnapshots(bool enabled)
    {
        impl->snapshotsEnabled = enabled;
        impl->snapshot.reset();
        impl->snapshotIndex.clear();
        impl->fullSyncNeeded = true;
    }
    std::shared_ptr<const SceneGeometrySnapshot> RenderSceneBridge::GeometrySnapshot() const
    {
        return impl->snapshot;
    }
    std::vector<RenderEntityRef> RenderSceneBridge::Entities(std::span<const Uuid> actors, bool staticOpaqueOnly) const
    {
        std::vector<RenderEntityRef> result;
        for (const auto &actor : actors) {
            const SceneGeometryInstance *geometry = nullptr;
            if (staticOpaqueOnly) {
                const auto found = impl->snapshotIndex.find(actor);
                if (!impl->snapshot || found == impl->snapshotIndex.end())
                    continue;
                geometry = &impl->snapshot->instances[found->second];
                if (geometry->state != SceneGeometryState::READY || !geometry->resources)
                    continue;
            }
            auto it = impl->active.lower_bound(Key{actor, {}, 0, 0});
            for (; it != impl->active.end() && std::get<0>(it->first) == actor; ++it) {
                const auto &slot = impl->slots[it->second];
                if (!slot.occupied || slot.retiring || slot.destroyQueued)
                    continue;
                if (geometry) {
                    if (std::get<1>(it->first) != geometry->component)
                        continue;
                    const auto part = std::ranges::find_if(geometry->resources->parts, [&](const auto &part) {
                        return part.part == std::get<2>(it->first) && SupportsSceneHighlight(*geometry->resources, part);
                    });
                    if (part == geometry->resources->parts.end())
                        continue;
                }
                if (std::ranges::find(result, slot.id) == result.end())
                    result.push_back(slot.id);
            }
        }
        return result;
    }
    std::optional<RendererError> RenderSceneBridge::Append(FramePacket &packet, SceneId scene, ViewportId output, std::span<Actor *const> extraActors)
    {
        return impl->Append(packet, scene, output, extraActors);
    }
    const std::vector<RendererError> &RenderSceneBridge::GetIssues() const
    {
        return impl->issues;
    }
    uint64_t RenderSceneBridge::LastAppendEvaluatedActorCount() const
    {
        return impl->lastEvaluatedActorCount;
    }
    void RenderSceneBridge::OnEvent(const RendererEvent &event)
    {
        if (std::holds_alternative<RendererStopped>(event)) {
            impl->Bind(nullptr);
            impl->slots.clear();
            impl->freeSlots.clear();
            impl->pendingDestroySlots.clear();
            impl->published.clear();
            impl->boundScene = {};
            return;
        }
        if (const auto *destroyed = std::get_if<EntityDestroyed>(&event)) {
            const uint32_t idx = destroyed->entity.entity.index;
            if (idx < impl->slots.size()) {
                auto &slot = impl->slots[idx];
                if (slot.occupied && slot.retiring && slot.destroyQueued && slot.id == destroyed->entity) {
                    slot.occupied = false;
                    if (slot.id.entity.generation != UINT32_MAX) {
                        impl->freeSlots.push_back(idx);
                    }
                }
            }
        }
        if (const auto *destroyed = std::get_if<SceneDestroyed>(&event); (destroyed != nullptr) && destroyed->scene == impl->boundScene) {
            impl->Bind(nullptr);
            impl->slots.clear();
            impl->freeSlots.clear();
            impl->pendingDestroySlots.clear();
            impl->published.clear();
            impl->boundScene = {};
        }
        if (const auto *failure = std::get_if<ResourceStateChanged>(&event); (failure != nullptr) && failure->state == RenderResourceState::FAILED) {
            impl->issues.push_back(failure->error);
        }
    }
    std::optional<ViewDesc> RenderSceneBridge::Camera(SceneId scene, ViewportId output, Extent2D extent) const
    {
        if (!impl->world || (extent.width == 0u) || (extent.height == 0u)) {
            return {};
        }
        for (const auto &actor : impl->world->GetActors()) {
            const auto *camera = actor->GetComponent<CameraComponent>();
            if (camera == nullptr) {
                continue;
            }
            const auto &data = camera->GetData();
            if (!std::isfinite(data.fov) || data.fov <= 0 || data.fov >= std::numbers::pi_v<float> || !std::isfinite(data.nearZ) ||
                !std::isfinite(data.farZ) || data.nearZ <= 0 || data.farZ <= data.nearZ) {
                return {};
            }
            const auto world = WorldMatrix(*actor);
            if (!std::isfinite(world.Determinant()) || std::abs(world.Determinant()) < 0.000001f) {
                return {};
            }
            const float scale = 1.f / std::tan(data.fov * 0.5f);
            ViewDesc    view;
            view.scene          = scene;
            view.output         = output;
            view.view           = world.Inverse();
            view.cameraPosition = {world.v[12], world.v[13], world.v[14]};
            view.projection     = Matrix4{};
            std::ranges::fill(view.projection.v, 0.f);
            view.projection.v[0]  = scale * float(extent.height) / float(extent.width);
            view.projection.v[5]  = scale;
            view.projection.v[10] = data.farZ / (data.nearZ - data.farZ);
            view.projection.v[11] = -1;
            view.projection.v[14] = data.nearZ * data.farZ / (data.nearZ - data.farZ);
            return view;
        }
        return {};
    }
} // namespace sky::aurora
