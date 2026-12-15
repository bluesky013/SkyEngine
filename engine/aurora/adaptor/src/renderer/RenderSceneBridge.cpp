#include <aurora/adaptor/renderer/RenderSceneBridge.h>

#include <algorithm>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/LodGroupComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/components/SkeletalMeshComponent.h>
#include <aurora/adaptor/components/SpotLightComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/adaptor/renderer/ISceneLightInputProvider.h>
#include <aurora/renderer/streaming/TextureStreamingCvars.h>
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
            return std::tuple{key.product, key.revision, key.usageVariant, key.deviceEpoch, key.residency};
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
            RenderEntityRef    id;
            CreateRenderEntity state;
            uint64_t           revision = 0;
            bool               occupied = false, retiring = false, destroyQueued = false;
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
                const bool lightChanged      = slot.state.light != next.light;
                if (!transformChanged && !visibilityChanged && !meshChanged && !skinningChanged && !lightChanged)
                    return {};
                if (slot.revision >= UINT64_MAX - 6) {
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
            state.world    = instance.world;
            state.skinning = instance.skinning;
            return instance.resources->geometry;
        }
        struct StreamingDraw {
            std::shared_ptr<const SceneMeshResources> resources;
            Matrix4                                   world;
            std::optional<AABB>                       bounds;
        };
        void StreamingUpdate(FramePacket &packet, std::span<const StreamingDraw> draws)
        {
            if (!TextureStreamingEnabled() || !lastView || lastExtent.width == 0 || lastExtent.height == 0) {
                return;
            }

            const uint64_t revision = resources->LoadedRevision();
            if (revision != streamingRevision) {
                streamingInfoCache.clear();
                sentStreamingSources.clear();
                streamingSourcesResetPending = true;
                streamingRevision            = revision;
            }

            const float                               projY      = lastView->projection.v[5] > 1e-6F ? lastView->projection.v[5] : 1.0F;
            const float                               halfHeight = std::max(static_cast<float>(lastExtent.height) * 0.5F, 1.0F);
            std::map<Uuid, TextureStreamingCandidate> candidates;
            std::map<Uuid, float>                     densities;
            std::vector<StreamingTextureSource>       newSources;

            for (const auto &draw : draws) {
                if (!draw.resources || draw.resources->parts.empty()) {
                    continue;
                }
                const auto &resource = *draw.resources;
                AABB        localBounds = draw.bounds.value_or(AABB{});
                if (!draw.bounds.has_value()) {
                    const auto mesh = std::find_if(resource.payloads.begin(), resource.payloads.end(),
                                                   [&](const auto &payload) { return payload && payload->resource == resource.parts.front().mesh.resource; });
                    if (mesh != resource.payloads.end() && (*mesh)->metadata.bounds) {
                        localBounds = *(*mesh)->metadata.bounds;
                    }
                }
                const AABB    worldBounds   = AABB::Transform(localBounds, draw.world);
                const Vector3 center        = (worldBounds.min + worldBounds.max) * 0.5F;
                const float   radius        = std::max((worldBounds.max - worldBounds.min).Length() * 0.5F, 0.01F);
                const float   distance      = std::max((center - lastView->cameraPosition).Length(), 0.01F);
                const float   worldPerPixel = 2.0F * distance / (projY * static_cast<float>(lastExtent.height));
                const float   scaleX        = Vector3{draw.world.v[0], draw.world.v[1], draw.world.v[2]}.Length();
                const float   scaleY        = Vector3{draw.world.v[4], draw.world.v[5], draw.world.v[6]}.Length();
                const float   scaleZ        = Vector3{draw.world.v[8], draw.world.v[9], draw.world.v[10]}.Length();
                // Surface-area-weighted RMS scale: exact on uniform scale, avoids over-penalizing non-uniform axes.
                const float   areaScale     = std::sqrt(std::max((scaleX * scaleY + scaleY * scaleZ + scaleZ * scaleX) / 3.0F, 0.0F));
                const float   scale         = std::max(areaScale > 1e-4F ? areaScale : std::max({scaleX, scaleY, scaleZ}), 0.001F);
                const float   coverage      = std::clamp(radius * projY / distance / halfHeight, 0.0F, 1.0F);

                for (const auto &part : resource.parts) {
                    const auto material = std::find_if(resource.payloads.begin(), resource.payloads.end(),
                                                       [&](const auto &payload) { return payload && payload->resource == part.material.resource; });
                    if (material == resource.payloads.end() || !(*material)->material) {
                        continue;
                    }
                    const float uvArea = part.densityValid ? part.uvArea : 1.0F;
                    const float localArea =
                        part.densityValid ? part.localSurfaceArea : std::max(4.0F * std::numbers::pi_v<float> * radius * radius, 1e-4F);
                    const float density = std::sqrt(uvArea / localArea);
                    for (const auto &technique : (*material)->material->techniques) {
                        for (const auto &image : technique.parameters.images) {
                            const Uuid id     = image.resource.product;
                            auto       cached = streamingInfoCache.find(id);
                            if (cached == streamingInfoCache.end()) {
                                const auto described = resources->DescribeTexture(id, info);
                                if (!described) {
                                    continue;
                                }
                                cached = streamingInfoCache.emplace(id, *described).first;
                            }
                            const auto &texture = cached->second;
                            if (sentStreamingSources.insert(id).second) {
                                newSources.push_back(texture);
                            }
                            auto &candidate = candidates[id];
                            if (!candidate.key.product) {
                                candidate.key            = texture.key;
                                candidate.mipLevels      = texture.mipLevels;
                                candidate.width          = texture.width;
                                candidate.height         = texture.height;
                                candidate.fallbackMip    = texture.fallbackMip;
                                candidate.fullBytes      = texture.fullBytes;
                                candidate.fallbackBytes  = texture.fallbackBytes;
                                candidate.priorityWeight = texture.priorityWeight;
                                candidate.mipBias        = texture.mipBias;
                                candidate.alwaysResident = texture.alwaysResident;
                                candidate.streamable     = true;
                            }
                            const auto densityFound = densities.find(id);
                            if (densityFound == densities.end() || density > densityFound->second) {
                                candidate.uvArea           = uvArea;
                                candidate.localSurfaceArea = localArea;
                                densities[id]              = density;
                            }
                            candidate.instances.push_back(
                                {.worldUnitsPerPixel = worldPerPixel, .scaleFactor = scale, .screenCoverage = coverage, .visible = true});
                            candidate.lastUsedFrame = packet.sequence;
                        }
                    }
                }
            }

            for (const auto &[id, texture] : streamingInfoCache) {
                if (candidates.find(id) != candidates.end()) {
                    continue;
                }
                auto &candidate          = candidates[id];
                candidate.key            = texture.key;
                candidate.mipLevels      = texture.mipLevels;
                candidate.width          = texture.width;
                candidate.height         = texture.height;
                candidate.fallbackMip    = texture.fallbackMip;
                candidate.fullBytes      = texture.fullBytes;
                candidate.fallbackBytes  = texture.fallbackBytes;
                candidate.priorityWeight = texture.priorityWeight;
                candidate.mipBias        = texture.mipBias;
                candidate.alwaysResident = texture.alwaysResident;
                candidate.streamable     = true;
                candidate.lastUsedFrame  = 0;
            }

            std::vector<TextureStreamingCandidate> candidateList;
            candidateList.reserve(candidates.size());
            for (auto &[id, candidate] : candidates) {
                candidate.readBytes = candidate.fullBytes;
                candidateList.push_back(std::move(candidate));
            }
            const bool resetSources      = streamingSourcesResetPending;
            streamingSourcesResetPending = false;
            packet.streaming             = StreamingFrameInput{
                            .frame        = {packet.sequence},
                            .memory       = info.memory,
                            .sources      = std::move(newSources),
                            .candidates   = std::move(candidateList),
                            .resetSources = resetSources,
            };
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
            std::vector<StreamingDraw>                             streamingDraws;
            const auto                                             add = [&](const Key &key, CreateRenderEntity next) {
                seen.insert(key);
                if (const auto error = Upsert(packet, scene, key, std::move(next))) {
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
                        const bool isStatic   = type == TypeInfo<StaticMeshComponent>::RegisteredId();
                        const bool isSkeletal = type == TypeInfo<SkeletalMeshComponent>::RegisteredId();
                        const bool isLodGroup = type == TypeInfo<LodGroupComponent>::RegisteredId();
                        if (isStatic || isSkeletal || isLodGroup) {
                            const bool                       skinned = isSkeletal;
                            StaticMeshComponentData          data;
                            const SkeletalMeshComponentData *skinConfig = nullptr;
                            if (skinned) {
                                skinConfig = &static_cast<const SkeletalMeshComponent &>(*component).GetData();
                                data       = {skinConfig->mesh, skinConfig->material, skinConfig->castShadow, skinConfig->receiveShadow};
                            } else if (isLodGroup) {
                                const auto &lodComp = static_cast<const LodGroupComponent &>(*component);
                                const auto &lodData = lodComp.GetData();
                                if (!lodData.lodGroup || !lodComp.IsLodGroupLoaded())
                                    continue;
                                const auto *asset = lodComp.GetLodGroupAsset();
                                if (!asset || asset->Data().levels.empty() || !asset->Data().levels.front().mesh)
                                    continue;
                                data = {asset->Data().levels.front().mesh, {}, lodData.castShadow, lodData.receiveShadow};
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
                            CreateRenderEntity  skeletalState;
                            SceneResourceResult result;
                            if (skinned) {
                                result = ResolveSkeletal(*actor, type, *skinConfig, matrix, skeletalState);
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
                            if (!(*ready)->parts.empty()) {
                                const auto &drawWorld  = skinned ? skeletalState.world : matrix;
                                const auto  drawBounds = skinned && skeletalState.skinning
                                                             ? std::optional<AABB>{skeletalState.skinning->bounds}
                                                             : (instance ? instance->bounds : resources->MeshBounds(data.mesh));
                                streamingDraws.push_back({.resources = *ready, .world = drawWorld, .bounds = drawBounds});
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
                                CreateRenderEntity next = skinned ? skeletalState : CreateRenderEntity{};
                                if (!skinned) {
                                    next.world = matrix;
                                }
                                next.mesh = RenderMeshDesc{.mesh          = part.mesh,
                                                           .material      = part.material,
                                                           .subMesh       = part.part,
                                                           .castShadow    = data.castShadow,
                                                           .receiveShadow = data.receiveShadow};
                                if (!add({actor->GetUuid(), type, part.part}, std::move(next)) && instance) {
                                    instance->state   = SceneGeometryState::ERROR;
                                    instance->message = issues.back().message;
                                }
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
                                    if (const auto &overrideValue = std::get<std::optional<RenderLightDesc>>(input))
                                        light = *overrideValue;
                                }
                            }
                            next.light = light;
                            add({actor->GetUuid(), type, 0}, std::move(next));
                        }
                    }
                }
            }
            StreamingUpdate(packet, streamingDraws);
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
        std::map<Uuid, StreamingTextureSource>              streamingInfoCache;
        std::set<Uuid>                                         sentStreamingSources;
        uint64_t                                               streamingRevision            = 0;
        bool                                                   streamingSourcesResetPending = false;
        std::optional<ViewDesc>                                lastView;
        Extent2D                                               lastExtent{};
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
            impl->streamingInfoCache.clear();
            impl->sentStreamingSources.clear();
            impl->streamingRevision            = 0;
            impl->streamingSourcesResetPending = true;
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
            impl->streamingInfoCache.clear();
            impl->sentStreamingSources.clear();
            impl->streamingRevision            = 0;
            impl->streamingSourcesResetPending = true;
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
            impl->lastView        = view;
            impl->lastExtent      = extent;
            return view;
        }
        return {};
    }
} // namespace sky::aurora
