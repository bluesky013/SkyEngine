#include <aurora/adaptor/renderer/RenderSceneBridge.h>

#include <algorithm>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/SpotLightComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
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
        using Key = std::tuple<Uuid, Uuid, uint32_t>;
        auto ResourceKey(const RenderResourceKey &key)
        {
            return std::tuple{key.product, key.revision, key.usageVariant, key.deviceEpoch};
        }
        bool Same(const RenderEntityDesc &a, const RenderEntityDesc &b)
        {
            const auto &x = a.properties.light;
            const auto &y = b.properties.light;
            return std::equal(std::begin(a.world.v), std::end(a.world.v), std::begin(b.world.v)) && a.mesh.resource == b.mesh.resource &&
                   a.material.resource == b.material.resource && a.visibilityMask == b.visibilityMask && a.properties.tags == b.properties.tags &&
                   a.properties.subMesh == b.properties.subMesh && a.properties.castShadow == b.properties.castShadow &&
                   a.properties.receiveShadow == b.properties.receiveShadow && a.properties.temporalReset == b.properties.temporalReset &&
                   a.properties.skinning == b.properties.skinning && x.color == y.color &&
                   x.intensity == y.intensity && x.range == y.range && x.kind == y.kind && x.direction == y.direction &&
                   x.innerConeAngle == y.innerConeAngle && x.outerConeAngle == y.outerConeAngle && x.castShadow == y.castShadow && x.unit == y.unit;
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
    } // namespace

    struct RenderSceneBridge::Impl final : IWorldEvent, ISceneComponentEvent {
        struct SkeletalInstance {
            SkeletalMeshComponentData                     config;
            Uuid                                          generation = Uuid::Create();
            std::shared_ptr<const SceneSkeletalResources> resources;
            std::shared_ptr<const RenderSkinningData>     skinning;
            Matrix4                                       world = RenderIdentityMatrix();
        };
        std::map<std::pair<Uuid, Uuid>, SkeletalInstance> skeletal;
        struct Slot {
            RenderEntityRef  id;
            RenderEntityDesc desc;
            uint64_t         revision = 0;
            bool             occupied = false, retiring = false, destroyQueued = false;
        };
        struct TransformWatch final : ITransformEvent {
            explicit TransformWatch(Actor *actor, uint64_t &revision) : actor(actor), revision(revision)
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
            }
            const Matrix4 &Read()
            {
                if (dirty) {
                    matrix = WorldMatrix(*actor);
                    dirty  = false;
                }
                return matrix;
            }
            uint64_t &revision;
            Actor    *actor;
            bool      dirty = true;
            Matrix4   matrix;
        };
        Impl(RendererInfo value, std::shared_ptr<ISceneResourceSource> source) : info(value), resources(std::move(source))
        {
        }
        ~Impl()
        {
            Bind(nullptr);
        }

        void Remove(const Uuid &actor, const Uuid *component = nullptr)
        {
            if (environmentActor == actor && (!component || *component == TypeInfo<EnvironmentComponent>::RegisteredId()))
                retainedEnvironment.reset();
            ++geometryRevision;
            instanceGenerations.erase(actor);
            std::erase_if(skeletal, [&](const auto &item) { return item.first.first == actor && (!component || item.first.second == *component); });
            std::erase_if(active, [&](const auto &item) {
                if (std::get<0>(item.first) != actor || (component && std::get<1>(item.first) != *component)) {
                    return false;
                }
                slots[item.second].retiring = true;
                return true;
            });
        }
        void OnActorAttached(Actor *actor) override
        {
            ++geometryRevision;
            if (!watches.contains(actor->GetUuid())) {
                watches.emplace(actor->GetUuid(), std::make_unique<TransformWatch>(actor, geometryRevision));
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
            if (!attached && (component.GetActor() != nullptr)) {
                Remove(component.GetActor()->GetUuid(), &component.GetTypeId());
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
            snapshotIndex.clear();
            instanceGenerations.clear();
            ++geometryRevision;
            watches.clear();
            for (const auto &[key, index] : active) {
                slots[index].retiring = true;
            }
            active.clear();
            world = next;
            if (world) {
                WorldEvent::Connect(world.Get(), this);
                Event<ISceneComponentEvent>::Connect(world.Get(), this);
                for (const auto &actor : world->GetActors()) {
                    OnActorAttached(actor.get());
                }
            }
        }
        std::optional<RendererError> Upsert(FramePacket &packet, SceneId scene, const Key &key, RenderEntityDesc desc)
        {
            if (!IsValidRenderEntityDesc(desc)) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene component contains invalid render values"};
            }
            const auto found = active.find(key);
            if (found != active.end()) {
                auto &slot = slots[found->second];
                if (!Same(slot.desc, desc)) {
                    if (slot.revision >= UINT64_MAX - 1) {
                        return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene binding revision exhausted"};
                    }
                    ++slot.revision;
                    desc.mesh.bindingRevision = desc.material.bindingRevision = slot.revision + 1;
                    slot.desc                                                 = desc;
                    packet.commands.emplace_back(UpdateRenderEntity{.id = slot.id, .desc = desc, .revision = slot.revision});
                }
                return {};
            }
            size_t index = 0;
            while (index < slots.size() && (slots[index].occupied || slots[index].id.entity.generation == UINT32_MAX)) {
                ++index;
            }
            if (index == slots.size()) {
                if (index >= 8192) {
                    return RendererError{.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene bridge entity budget exceeded"};
                }
                slots.emplace_back();
            }
            auto &slot    = slots[index];
            slot.id       = {.scene = scene, .entity = {static_cast<uint32_t>(index), slot.id.entity.generation + 1}};
            slot.occupied = true;
            slot.retiring = slot.destroyQueued = false;
            slot.revision                      = 0;
            desc.mesh.bindingRevision = desc.material.bindingRevision = 1;
            slot.desc                                                 = desc;
            active.emplace(key, static_cast<uint32_t>(index));
            packet.commands.emplace_back(CreateRenderEntity{.id = slot.id, .desc = desc});
            return {};
        }
        std::shared_ptr<const SceneMeshResources>
        ResolveSkeletal(Actor &actor, const Uuid &type, const SkeletalMeshComponentData &config, const Matrix4 &matrix, RenderEntityDesc &desc)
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
                } else if (config.pose == SkeletalPoseMode::SameActorAnimation) {
                    const auto *source = Interface<ISkeletalPoseSource>::Get()->GetApi();
                    if (!source) {
                        issues.push_back({RendererErrorCode::UNSUPPORTED, "SameActorAnimation requires an animation pose provider"});
                        valid = false;
                    } else {
                        const auto found   = source->Describe(world.Get(), actor.GetUuid());
                        auto       pose    = source->Query(found.instance, candidate.skeleton);
                        const bool current = pose.instance.world == world.Get() && pose.instance.worldEpoch == world->GetRuntimeId() &&
                                             pose.instance.actor == actor.GetUuid() && pose.instance.generation;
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
            desc.world               = instance.world;
            desc.properties.skinning = instance.skinning;
            return instance.resources->geometry;
        }
        std::optional<RendererError> Append(FramePacket &packet, SceneId scene, ViewportId output, std::span<Actor *const> extraActors)
        {
            issues.clear();
            if (!scene.IsValid() || (packet.sequence == 0u) || (info.deviceEpoch == 0u) || !resources) {
                return RendererError{.code    = RendererErrorCode::INVALID_ARGUMENT,
                                     .message = "Scene bridge requires a scene, packet sequence and resource source"};
            }
            if (boundScene.IsValid() && boundScene != scene) {
                return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene bridge cannot change renderer scene while alive"};
            }
            auto geometry = snapshotsEnabled ? std::make_shared<SceneGeometrySnapshot>() : nullptr;
            boundScene    = scene;
            std::set<Key>                                          seen;
            std::map<decltype(ResourceKey({})), RenderResourceKey> used;
            const auto                                             add = [&](const Key &key, RenderEntityDesc desc) {
                seen.insert(key);
                if (const auto error = Upsert(packet, scene, key, desc)) {
                    issues.push_back(*error);
                    return false;
                }
                return true;
            };
            if (world) {
                const auto &worldActors = world->GetActors();
                for (size_t index = 0; index < worldActors.size() + extraActors.size(); ++index) {
                    const bool inWorld = index < worldActors.size();
                    auto      *actor   = inWorld ? worldActors[index].get() : extraActors[index - worldActors.size()];
                    if (!actor)
                        return RendererError{.code = RendererErrorCode::INVALID_ARGUMENT, .message = "Scene bridge requires a valid extra actor"};
                    const auto watch  = watches.find(actor->GetUuid());
                    const auto matrix = watch != watches.end() ? watch->second->Read() : WorldMatrix(*actor);
                    for (const auto &[type, component] : actor->GetComponents()) {
                        if (type == TypeInfo<StaticMeshComponent>::RegisteredId() || type == TypeInfo<SkeletalMeshComponent>::RegisteredId()) {
                            const bool                       skinned = type == TypeInfo<SkeletalMeshComponent>::RegisteredId();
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
                            if (geometry && inWorld) {
                                instance            = &geometry->instances.emplace_back();
                                instance->actor     = actor->GetUuid();
                                instance->component = type;
                                auto identity       = instanceGenerations.find(instance->actor);
                                if (identity == instanceGenerations.end())
                                    identity = instanceGenerations.emplace(instance->actor, ++nextInstanceGeneration).first;
                                instance->generation = identity->second;
                                instance->mesh       = data.mesh;
                                instance->material   = data.material;
                                instance->world      = matrix;
                            }
                            RenderEntityDesc    skeletalDesc;
                            SceneResourceResult result;
                            if (skinned) {
                                result = ResolveSkeletal(*actor, type, *skinConfig, matrix, skeletalDesc);
                            } else {
                                result = resources->ResolveMesh(data.mesh, data.material, info);
                            }
                            if (instance) {
                                instance->bounds = skinned && skeletalDesc.properties.skinning
                                                       ? std::optional<AABB>{skeletalDesc.properties.skinning->bounds}
                                                       : resources->MeshBounds(data.mesh);
                                if (skinned) {
                                    instance->state      = SceneGeometryState::UNSUPPORTED;
                                    instance->message    = "Skeletal geometry supports bounds only; exact picking and highlight are unsupported";
                                    instance->selectable = false;
                                    instance->occluder   = false;
                                    instance->world      = skeletalDesc.world;
                                }
                            }
                            if (const auto *error = std::get_if<RendererError>(&result)) {
                                issues.push_back(*error);
                                if (instance) {
                                    instance->state =
                                        error->code == RendererErrorCode::UNSUPPORTED ? SceneGeometryState::UNSUPPORTED : SceneGeometryState::ERROR;
                                    instance->message = error->message;
                                }
                                continue;
                            }
                            const auto *ready = std::get_if<std::shared_ptr<const SceneMeshResources>>(&result);
                            if ((ready == nullptr) || !*ready) {
                                continue;
                            }
                            if (instance) {
                                instance->state   = SceneGeometryState::ERROR;
                                instance->message = "Scene resources failed validation";
                            }
                            if ((*ready)->parts.size() > 8192 || (*ready)->payloads.size() > 8193) {
                                issues.push_back({.code = RendererErrorCode::OUT_OF_MEMORY, .message = "Scene mesh part budget exceeded"});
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
                                if (!payload)
                                    continue;
                                used.emplace(ResourceKey(payload->resource), payload->resource);
                                if (published.emplace(ResourceKey(payload->resource), payload->resource).second) {
                                    packet.commands.emplace_back(ResourceCpuReady{*payload});
                                }
                            }
                            for (const auto &part : (*ready)->parts) {
                                RenderEntityDesc desc = skinned ? skeletalDesc : RenderEntityDesc{};
                                if (!skinned) {
                                    desc.world = matrix;
                                }
                                desc.mesh                     = part.mesh;
                                desc.material                 = part.material;
                                desc.properties.subMesh       = part.part;
                                desc.properties.castShadow    = data.castShadow;
                                desc.properties.receiveShadow = data.receiveShadow;
                                if (!add({actor->GetUuid(), type, part.part}, desc) && instance) {
                                    instance->state   = SceneGeometryState::ERROR;
                                    instance->message = issues.back().message;
                                }
                            }
                        } else {
                            RenderEntityDesc desc;
                            desc.world           = matrix;
                            desc.properties.tags = 0;
                            auto &light          = desc.properties.light;
                            if (type == TypeInfo<PointLightComponent>::RegisteredId()) {
                                const auto &data = static_cast<const PointLightComponent &>(*component).GetData();
                                light.color      = data.color;
                                light.intensity  = data.intensity;
                                light.unit       = data.unit;
                                light.range      = data.range;
                            } else if (type == TypeInfo<DirectLightComponent>::RegisteredId()) {
                                const auto &data = static_cast<const DirectLightComponent &>(*component).GetData();
                                light.color      = data.color;
                                light.intensity  = data.intensity;
                                light.unit       = data.unit;
                                light.kind       = RenderLightKind::DIRECTIONAL;
                                light.castShadow = data.castShadow;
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
                                continue;
                            }
                            light.direction = Direction(matrix);
                            if (light.kind == RenderLightKind::DIRECTIONAL) {
                                if (auto *provider = Interface<ISceneLightInputProvider>::Get()->GetApi()) {
                                    auto input = provider->Evaluate(world->GetRuntimeId(), actor->GetUuid(), light);
                                    if (const auto *error = std::get_if<RendererError>(&input)) {
                                        issues.push_back(*error);
                                        seen.insert({actor->GetUuid(), type, 0});
                                        continue;
                                    }
                                    if (const auto &overrideValue = std::get<std::optional<RenderPointLight>>(input))
                                        light = *overrideValue;
                                }
                            }
                            add({actor->GetUuid(), type, 0}, desc);
                        }
                    }
                }
            }
            if (geometry) {
                const auto               sourceRevision  = resources->Revision();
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
                    const auto &previous   = snapshot->instances[found->second];
                    const bool  transform  = !std::equal(std::begin(current.world.v), std::end(current.world.v), std::begin(previous.world.v));
                    bool        mesh       = current.mesh != previous.mesh || current.generation != previous.generation;
                    bool        capability = current.material != previous.material || current.visibilityMask != previous.visibilityMask;
                    if (previous.resources && current.resources) {
                        mesh |= previous.resources->parts.size() != current.resources->parts.size();
                        capability |= previous.resources->parts.size() != current.resources->parts.size();
                        for (size_t j = 0; j < std::min(previous.resources->parts.size(), current.resources->parts.size()); ++j) {
                            const auto &x = previous.resources->parts[j], &y = current.resources->parts[j];
                            mesh |= x.part != y.part || x.mesh.resource != y.mesh.resource;
                            capability |= x.surface != y.surface || x.material.resource != y.material.resource;
                        }
                    }
                    // Equal resource keys promise immutable bytes; a producer may return a fresh shared owner each extraction.
                    if (!mesh && !capability && current.state == SceneGeometryState::READY && previous.state == SceneGeometryState::READY)
                        current.resources = previous.resources;
                    const bool bounds = current.bounds.has_value() != previous.bounds.has_value() ||
                                        (current.bounds && previous.bounds &&
                                         (current.bounds->min != previous.bounds->min || current.bounds->max != previous.bounds->max));
                    const bool ready =
                        current.state != previous.state || current.resources != previous.resources || bounds || current.message != previous.message;
                    current.transformRevision  = previous.transformRevision + uint64_t(transform);
                    current.geometryRevision   = previous.geometryRevision + uint64_t(mesh);
                    current.capabilityRevision = previous.capabilityRevision + uint64_t(capability);
                    current.readinessRevision  = previous.readinessRevision + uint64_t(ready);
                    if (transform || mesh || capability || ready)
                        geometry->changed.push_back(i);
                    semanticChanged |= transform || mesh || capability;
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
                for (const auto &actor : world->GetActors()) {
                    if (const auto *component = actor->GetComponent<EnvironmentComponent>()) {
                        environment = component;
                        actorId     = actor->GetUuid();
                        retainedOwnerPresent |= actorId == environmentActor;
                        ++count;
                    }
                }
                if (!retainedOwnerPresent)
                    retainedEnvironment.reset();
                if (count > 1) {
                    issues.push_back({.code = RendererErrorCode::INVALID_ARGUMENT, .message = "World requires at most one environment component"});
                } else if (environment != nullptr) {
                    const auto             &data = environment->GetData();
                    const SceneViewSettings viewSettings{.hdr                          = data.hdr ? 1u : 0u,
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
                                                         .tsaa                         = data.tsaa};
                    if (ValidateSceneExposure(viewSettings) || ValidateSceneGi(data.gi) || !std::isfinite(data.intensity) || data.intensity < 0 ||
                        data.intensity > 64) {
                        issues.push_back({.code    = RendererErrorCode::INVALID_ARGUMENT,
                                          .message = "Environment display, medium lighting or intensity is outside its supported range"});
                    } else {
                        retainedEnvironment = data;
                        environmentActor    = actorId;
                    }
                }
                if (retainedEnvironment) {
                    const auto             &data = *retainedEnvironment;
                    const SceneViewSettings viewSettings{.hdr                          = data.hdr ? 1u : 0u,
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
                                                         .tsaa                         = data.tsaa};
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
                        images[i] = payload.resource;
                        used.emplace(ResourceKey(payload.resource), payload.resource);
                        if (published.emplace(ResourceKey(payload.resource), payload.resource).second) {
                            packet.commands.emplace_back(ResourceCpuReady{payload});
                        }
                    }
                    packet.extensions.push_back(SceneViewInput(Name("aurora.scene"), output, viewSettings, images));
                }
            }
            std::erase_if(active, [&](const auto &item) {
                if (seen.contains(item.first)) {
                    return false;
                }
                slots[item.second].retiring = true;
                return true;
            });
            for (auto &slot : slots) {
                if (slot.occupied && slot.retiring && !slot.destroyQueued) {
                    packet.commands.emplace_back(DestroyRenderEntity{slot.id});
                    slot.destroyQueued = true;
                }
            }
            std::erase_if(published, [&](const auto &item) {
                if (used.contains(item.first)) {
                    return false;
                }
                packet.releasedResources.push_back(item.second);
                return true;
            });
            return {};
        }
        RendererInfo                                           info;
        std::shared_ptr<ISceneResourceSource>                  resources;
        WorldPtr                                               world;
        std::optional<EnvironmentData>                         retainedEnvironment;
        Uuid                                                   environmentWorld, environmentActor;
        bool                                                   snapshotsEnabled = false;
        uint64_t                                               geometryRevision = 0, resourceRevision = 0;
        std::shared_ptr<const SceneGeometrySnapshot>           snapshot;
        std::map<Uuid, uint32_t>                               snapshotIndex;
        std::map<Uuid, uint64_t>                               instanceGenerations;
        uint64_t                                               snapshotVersion = 0, nextInstanceGeneration = 0;
        SceneId                                                boundScene;
        std::map<Uuid, std::unique_ptr<TransformWatch>>        watches;
        std::map<Key, uint32_t>                                active;
        std::vector<Slot>                                      slots;
        std::map<decltype(ResourceKey({})), RenderResourceKey> published;
        std::vector<RendererError>                             issues;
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
            auto it = impl->active.lower_bound(Key{actor, {}, 0});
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
    void RenderSceneBridge::OnEvent(const RendererEvent &event)
    {
        if (std::holds_alternative<RendererStopped>(event)) {
            impl->Bind(nullptr);
            impl->slots.clear();
            impl->published.clear();
            impl->boundScene = {};
            return;
        }
        if (const auto *destroyed = std::get_if<EntityDestroyed>(&event)) {
            for (auto &slot : impl->slots) {
                if (slot.occupied && slot.retiring && slot.destroyQueued && slot.id == destroyed->entity) {
                    slot.occupied = false;
                }
            }
        }
        if (const auto *destroyed = std::get_if<SceneDestroyed>(&event); (destroyed != nullptr) && destroyed->scene == impl->boundScene) {
            impl->Bind(nullptr);
            impl->slots.clear();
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
