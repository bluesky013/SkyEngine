#include "scene/CpuSceneStore.h"
#include "scene/FrozenCpuFrame.h"

#include <algorithm>
#include <cmath>
#include <compare>
#include <condition_variable>
#include <mutex>
#include <set>
#include <type_traits>

namespace sky::aurora {
    namespace {
        enum class ObjectKind { SCENE, ENTITY, VIEW, VIEWPORT };
        struct ObjectKey {
            ObjectKind kind;
            uint32_t   parent                               = 0;
            uint32_t   parentGeneration                     = 0;
            uint32_t   index                                = 0;
            auto       operator<=>(const ObjectKey &) const = default;
        };
        struct Lifetime {
            uint32_t generation = 0;
            bool     alive      = false;
            bool     pending    = false;
            uint64_t revision   = 0;
        };
        using Lifetimes = std::map<ObjectKey, Lifetime>;

        ObjectKey Key(SceneId id)
        {
            return {ObjectKind::SCENE, 0, 0, id.index};
        }
        ObjectKey Key(ViewId id)
        {
            return {ObjectKind::VIEW, 0, 0, id.index};
        }
        ObjectKey Key(ViewportId id)
        {
            return {ObjectKind::VIEWPORT, 0, 0, id.index};
        }
        ObjectKey Key(RenderEntityRef id)
        {
            return {ObjectKind::ENTITY, id.scene.index, id.scene.generation, id.entity.index};
        }
        template <typename T>
        uint32_t Generation(T id)
        {
            return id.generation;
        }
        uint32_t Generation(RenderEntityRef id)
        {
            return id.entity.generation;
        }
        template <typename T>
        bool Valid(T id)
        {
            return id.IsValid();
        }
        bool Valid(RenderEntityRef id)
        {
            return id.scene.IsValid() && id.entity.IsValid();
        }

        bool Finite(const Matrix4 &matrix)
        {
            return std::all_of(std::begin(matrix.v), std::end(matrix.v), [](float v) { return std::isfinite(v); });
        }

        template <typename T>
        constexpr bool IsEntityCommand = std::is_same_v<T, CreateRenderEntity> || std::is_same_v<T, SetRenderTransform> ||
                                         std::is_same_v<T, SetRenderVisibility> || std::is_same_v<T, SetRenderMesh> ||
                                         std::is_same_v<T, RemoveRenderMesh> || std::is_same_v<T, SetRenderSkinning> ||
                                         std::is_same_v<T, RemoveRenderSkinning> || std::is_same_v<T, SetRenderInstances> ||
                                         std::is_same_v<T, RemoveRenderInstances> || std::is_same_v<T, SetRenderLight> ||
                                         std::is_same_v<T, RemoveRenderLight> || std::is_same_v<T, DestroyRenderEntity>;

        template <typename T>
        bool ValidCommand(const T &command)
        {
            if constexpr (IsEntityCommand<T>) {
                return IsValidRenderEntityCommand(command);
            }
            if (!Valid(command.id)) {
                return false;
            }
            if constexpr (requires { command.revision; }) {
                if (command.revision == 0) {
                    return false;
                }
            }
            if constexpr (std::is_same_v<T, CreateView> || std::is_same_v<T, UpdateView>) {
                const auto &desc = command.desc;
                return desc.depthMode < RenderDepthMode::END && Valid(desc.scene) && Valid(desc.output) && Finite(desc.view) &&
                       Finite(desc.projection) && std::isfinite(desc.cameraPosition.x) && std::isfinite(desc.cameraPosition.y) &&
                       std::isfinite(desc.cameraPosition.z);
            } else if constexpr (std::is_same_v<T, CreateViewport>) {
                const auto &desc = command.desc;
                return desc.format > PixelFormat::UNDEFINED && desc.format < PixelFormat::MAX &&
                       ((desc.kind == ViewportKind::OFFSCREEN && desc.nativeWindow == 0) ||
                        (desc.kind == ViewportKind::NATIVE_WINDOW && desc.nativeWindow != 0));
            }
            return true;
        }

        template <typename T>
        constexpr bool IsCreate = std::is_same_v<T, CreateScene> || std::is_same_v<T, CreateRenderEntity> || std::is_same_v<T, CreateView> ||
                                  std::is_same_v<T, CreateViewport>;
        template <typename T>
        constexpr bool IsDestroy = std::is_same_v<T, DestroyScene> || std::is_same_v<T, DestroyRenderEntity> || std::is_same_v<T, DestroyView> ||
                                   std::is_same_v<T, DestroyViewport>;

        class Preflight {
        public:
            explicit Preflight(const Lifetimes &current) : current(current)
            {
            }

            template <typename Id>
            bool Alive(Id id) const
            {
                const auto life = Lookup(Key(id));
                return life.alive && life.generation == Generation(id);
            }

            bool CheckDeferred(const DeferredEntityCommand &command, size_t index, PacketApplyResult &result)
            {
                return std::visit(
                    [&](const auto &action) {
                        using T = std::decay_t<decltype(action)>;
                        if (command.expectedRevision.has_value() == std::is_same_v<T, CreateRenderEntity>) {
                            result.error = RendererError{RendererErrorCode::INVALID_PACKET, "Invalid deferred revision precondition"};
                            return false;
                        }
                        if (command.expectedRevision) {
                            const auto found = current.find(Key(action.id));
                            if (found == current.end() || !found->second.alive || found->second.generation != action.id.entity.generation) {
                                result.skipped.push_back({index, CommandSkipReason::STALE_HANDLE, CommandSource::DEFERRED});
                                return false;
                            }
                            if (found->second.revision != *command.expectedRevision) {
                                result.skipped.push_back({index, CommandSkipReason::STALE_REVISION, CommandSource::DEFERRED});
                                return false;
                            }
                        }
                        return Check(RenderCommand{action}, index, result, CommandSource::DEFERRED);
                    },
                    command.action);
            }

            bool Check(const RenderCommand &command, size_t index, PacketApplyResult &result, CommandSource source = CommandSource::PACKET)
            {
                return std::visit(
                    [&](const auto &cmd) {
                        using T = std::decay_t<decltype(cmd)>;
                        if constexpr (std::is_same_v<T, ResourceCpuReady>) {
                            result.error = RendererError{RendererErrorCode::UNSUPPORTED, "Resource ingestion is not connected to the CPU store"};
                            return false;
                        } else {
                            if (!ValidCommand(cmd)) {
                                result.error = RendererError{RendererErrorCode::INVALID_PACKET, "Invalid command at index " + std::to_string(index)};
                                return false;
                            }
                            const auto skip = [&](CommandSkipReason reason) {
                                result.skipped.push_back({index, reason, source});
                                return false;
                            };
                            if constexpr (std::is_same_v<decltype(cmd.id), RenderEntityRef>) {
                                if (!Alive(cmd.id.scene)) {
                                    return skip(CommandSkipReason::STALE_HANDLE);
                                }
                            }
                            if constexpr (std::is_same_v<T, CreateView> || std::is_same_v<T, UpdateView>) {
                                if (!Alive(cmd.desc.scene) || !Alive(cmd.desc.output)) {
                                    return skip(CommandSkipReason::STALE_HANDLE);
                                }
                            }
                            auto life = Lookup(Key(cmd.id));
                            if constexpr (IsCreate<T>) {
                                if (life.pending) {
                                    return skip(CommandSkipReason::RETIREMENT_PENDING);
                                }
                                if (life.alive || Generation(cmd.id) <= life.generation) {
                                    return skip(CommandSkipReason::STALE_HANDLE);
                                }
                                life = {Generation(cmd.id), true, false, 0};
                            } else {
                                if (!life.alive || life.generation != Generation(cmd.id)) {
                                    return skip(CommandSkipReason::STALE_HANDLE);
                                }
                                if constexpr (IsDestroy<T>) {
                                    life.alive   = false;
                                    life.pending = true;
                                    deferredUpdated.erase(Key(cmd.id));
                                    result.retirements.emplace_back(cmd.id);
                                } else if constexpr (requires { cmd.revision; }) {
                                    const auto key = Key(cmd.id);
                                    if (source == CommandSource::PACKET && deferredUpdated.contains(key)) {
                                        const auto entry = current.find(key);
                                        if (entry != current.end() && cmd.revision <= entry->second.revision) {
                                            return skip(CommandSkipReason::STALE_REVISION);
                                        }
                                        life.revision = cmd.revision;
                                        deferredUpdated.erase(key);
                                    } else {
                                        if (cmd.revision <= life.revision) {
                                            return skip(CommandSkipReason::STALE_REVISION);
                                        }
                                        life.revision = cmd.revision;
                                        if (source == CommandSource::DEFERRED)
                                            deferredUpdated.insert(key);
                                        else
                                            deferredUpdated.erase(key);
                                    }
                                }
                            }
                            changed[Key(cmd.id)] = life;
                            return true;
                        }
                    },
                    command);
            }

            Lifetimes changed;

        private:
            Lifetime Lookup(ObjectKey key) const
            {
                if (const auto it = changed.find(key); it != changed.end()) {
                    return it->second;
                }
                const auto it = current.find(key);
                return it == current.end() ? Lifetime{} : it->second;
            }
            const Lifetimes    &current;
            std::set<ObjectKey> deferredUpdated;
        };

        void InvalidateDerived(CpuSceneState &scene, EntityId entity, bool mesh, bool light)
        {
            if (mesh) {
                if (auto *prepared = scene.registry.Get<PreparedMesh>(entity))
                    prepared->valid = false;
            }
            if (light) {
                if (auto *prepared = scene.registry.Get<PreparedLight>(entity))
                    prepared->valid = false;
            }
        }
    } // namespace

    const RenderEntitySlot *CpuSceneState::FindEntity(RenderEntityId entity) const
    {
        if (entity.index >= entitySlots.size())
            return nullptr;
        const auto &slot = entitySlots[entity.index];
        return slot.alive && slot.id == entity ? &slot : nullptr;
    }

    RenderEntityId CpuSceneState::ExternalId(EntityId entity) const
    {
        const uint32_t idx = GetEntityIndex(entity);
        return idx < entityToExternal.size() ? entityToExternal[idx] : RenderEntityId{};
    }

    uint64_t CpuSceneState::EntityRevision(EntityId entity) const
    {
        const auto ext = ExternalId(entity);
        if (ext.index >= entitySlots.size())
            return 0;
        const auto &slot = entitySlots[ext.index];
        return slot.alive && slot.id == ext ? slot.revision : 0;
    }

    void CpuSceneState::RebuildOrderedCaches()
    {
        const auto sortPool = [&]<typename T>(std::vector<EntityId> &out) {
            if (const auto *pool = registry.TryPool<T>()) {
                const auto &source = pool->EntityArray();
                out.assign(source.begin(), source.end());
                std::sort(out.begin(), out.end(), [&](EntityId a, EntityId b) { return ExternalId(a).index < ExternalId(b).index; });
            } else {
                out.clear();
            }
        };
        if (allDirty) {
            sortPool.template operator()<RenderTransform>(orderedAll);
            allDirty = false;
        }
        if (meshDirty) {
            sortPool.template operator()<PreparedMesh>(orderedMeshes);
            meshDirty = false;
        }
        if (lightDirty) {
            sortPool.template operator()<PreparedLight>(orderedLights);
            lightDirty = false;
        }
        if (skinningDirty) {
            sortPool.template operator()<RenderSkinning>(orderedSkinned);
            skinningDirty = false;
        }
        if (instancesDirty) {
            sortPool.template operator()<RenderInstances>(orderedInstanced);
            instancesDirty = false;
        }
    }

    struct CpuSceneStore::Storage {
        std::mutex                                         freezeMutex;
        std::condition_variable                            unfrozen;
        bool                                               frozen = false;
        Lifetimes                                          lifetimes;
        std::map<uint32_t, std::unique_ptr<CpuSceneState>> scenes;
        std::map<uint32_t, CpuViewState>                   views;
        std::map<uint32_t, CpuViewportState>               viewports;
        uint64_t                                           lastSequence        = 0;
        uint64_t                                           lastAppliedSequence = 0;
        bool                                               failed              = false;

        bool ApplyCommand(const RenderCommand &command, uint64_t sequence)
        {
            return std::visit(
                [&](const auto &cmd) -> bool {
                    using T = std::decay_t<decltype(cmd)>;
                    if constexpr (std::is_same_v<T, CreateScene>) {
                        auto scene                 = std::make_unique<CpuSceneState>();
                        scene->id                  = cmd.id;
                        scene->desc                = cmd.desc;
                        scene->lastChangedSequence = sequence;
                        scene->registry.Pool<RenderTransform>();
                        scene->registry.Pool<RenderVisibility>();
                        scene->registry.Pool<RenderMesh>();
                        scene->registry.Pool<RenderSkinning>();
                        scene->registry.Pool<RenderInstances>();
                        scene->registry.Pool<RenderLight>();
                        scene->registry.Pool<PreparedMesh>();
                        scene->registry.Pool<PreparedLight>();
                        scenes.emplace(cmd.id.index, std::move(scene));
                    } else if constexpr (std::is_same_v<T, DestroyScene>) {
                        scenes.erase(cmd.id.index);
                    } else if constexpr (IsEntityCommand<T>) {
                        CpuSceneState &scene = *scenes.at(cmd.id.scene.index);
                        if constexpr (std::is_same_v<T, CreateRenderEntity>) {
                            const auto entity = scene.registry.CreateEntity();
                            if (!IsValidEntity(entity)) {
                                return false;
                            }
                            const bool ok =
                                scene.registry.Add<RenderTransform>(entity, {cmd.world, 0}) != nullptr &&
                                scene.registry.Add<RenderVisibility>(
                                    entity, {cmd.visibility.mask, cmd.visibility.tags, cmd.visibility.temporalReset,
                                             cmd.visibility.minDrawDistance, cmd.visibility.maxDrawDistance, 0}) != nullptr &&
                                (!cmd.mesh || (scene.registry.Add<RenderMesh>(entity, {cmd.mesh->mesh, cmd.mesh->material, cmd.mesh->subMesh,
                                                                                       cmd.mesh->castShadow, cmd.mesh->receiveShadow, 0}) != nullptr &&
                                               scene.registry.Add<PreparedMesh>(entity, {}) != nullptr)) &&
                                (!cmd.skinning || scene.registry.Add<RenderSkinning>(entity, {cmd.skinning, 0}) != nullptr) &&
                                (!cmd.instances || scene.registry.Add<RenderInstances>(entity, {cmd.instances, 0}) != nullptr) &&
                                (!cmd.light || (scene.registry.Add<RenderLight>(entity, {*cmd.light, 0}) != nullptr &&
                                                scene.registry.Add<PreparedLight>(entity, {}) != nullptr));
                            if (!ok) {
                                scene.registry.DestroyEntity(entity);
                                return false;
                            }
                            if (cmd.id.entity.index >= scene.entitySlots.size())
                                scene.entitySlots.resize(cmd.id.entity.index + 1);
                            scene.entitySlots[cmd.id.entity.index] = {cmd.id.entity, entity, 0, true};
                            const uint32_t ecsIndex                = GetEntityIndex(entity);
                            if (ecsIndex >= scene.entityToExternal.size())
                                scene.entityToExternal.resize(ecsIndex + 1);
                            scene.entityToExternal[ecsIndex] = cmd.id.entity;
                            ++scene.liveEntityCount;
                            scene.allDirty = true;
                            if (cmd.mesh)
                                scene.meshDirty = true;
                            if (cmd.skinning)
                                scene.skinningDirty = true;
                            if (cmd.instances)
                                scene.instancesDirty = true;
                            if (cmd.light)
                                scene.lightDirty = true;
                        } else {
                            auto &slot = scene.entitySlots[cmd.id.entity.index];
                            if constexpr (std::is_same_v<T, DestroyRenderEntity>) {
                                if (scene.registry.Pool<PreparedMesh>().Contains(slot.entity))
                                    scene.meshDirty = true;
                                if (scene.registry.Pool<PreparedLight>().Contains(slot.entity))
                                    scene.lightDirty = true;
                                if (scene.registry.Pool<RenderSkinning>().Contains(slot.entity))
                                    scene.skinningDirty = true;
                                if (scene.registry.Pool<RenderInstances>().Contains(slot.entity))
                                    scene.instancesDirty = true;
                                scene.allDirty = true;
                                const uint32_t ecsIndex = GetEntityIndex(slot.entity);
                                if (ecsIndex < scene.entityToExternal.size())
                                    scene.entityToExternal[ecsIndex] = {};
                                scene.registry.DestroyEntity(slot.entity);
                                slot = {};
                                --scene.liveEntityCount;
                            } else if constexpr (std::is_same_v<T, SetRenderTransform>) {
                                auto *transform     = scene.registry.Get<RenderTransform>(slot.entity);
                                transform->world    = cmd.world;
                                transform->revision = cmd.revision;
                                slot.revision       = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, true);
                            } else if constexpr (std::is_same_v<T, SetRenderVisibility>) {
                                auto *visibility            = scene.registry.Get<RenderVisibility>(slot.entity);
                                visibility->mask            = cmd.visibility.mask;
                                visibility->tags            = cmd.visibility.tags;
                                visibility->temporalReset   = cmd.visibility.temporalReset;
                                visibility->minDrawDistance = cmd.visibility.minDrawDistance;
                                visibility->maxDrawDistance = cmd.visibility.maxDrawDistance;
                                visibility->revision        = cmd.revision;
                                slot.revision             = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, true);
                            } else if constexpr (std::is_same_v<T, SetRenderMesh>) {
                                const bool existed = scene.registry.Pool<RenderMesh>().Contains(slot.entity);
                                if (!scene.registry.Add<RenderMesh>(slot.entity, {cmd.mesh.mesh, cmd.mesh.material, cmd.mesh.subMesh,
                                                                                  cmd.mesh.castShadow, cmd.mesh.receiveShadow, cmd.revision}))
                                    return false;
                                if (!existed) {
                                    if (!scene.registry.Add<PreparedMesh>(slot.entity, {}))
                                        return false;
                                    scene.meshDirty = true;
                                }
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, false);
                            } else if constexpr (std::is_same_v<T, RemoveRenderMesh>) {
                                if (scene.registry.Pool<RenderMesh>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderMesh>(slot.entity);
                                    scene.registry.Remove<PreparedMesh>(slot.entity);
                                    scene.meshDirty = true;
                                }
                                if (scene.registry.Pool<RenderSkinning>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderSkinning>(slot.entity);
                                    scene.skinningDirty = true;
                                }
                                if (scene.registry.Pool<RenderInstances>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderInstances>(slot.entity);
                                    scene.instancesDirty = true;
                                }
                                slot.revision = cmd.revision;
                            } else if constexpr (std::is_same_v<T, SetRenderSkinning>) {
                                const bool existed = scene.registry.Pool<RenderSkinning>().Contains(slot.entity);
                                if (!scene.registry.Add<RenderSkinning>(slot.entity, {cmd.skinning, cmd.revision}))
                                    return false;
                                if (!existed)
                                    scene.skinningDirty = true;
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, false);
                            } else if constexpr (std::is_same_v<T, RemoveRenderSkinning>) {
                                if (scene.registry.Pool<RenderSkinning>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderSkinning>(slot.entity);
                                    scene.skinningDirty = true;
                                }
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, false);
                            } else if constexpr (std::is_same_v<T, SetRenderInstances>) {
                                const bool existed = scene.registry.Pool<RenderInstances>().Contains(slot.entity);
                                if (!scene.registry.Add<RenderInstances>(slot.entity, {cmd.instances, cmd.revision}))
                                    return false;
                                if (!existed)
                                    scene.instancesDirty = true;
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, false);
                            } else if constexpr (std::is_same_v<T, RemoveRenderInstances>) {
                                if (scene.registry.Pool<RenderInstances>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderInstances>(slot.entity);
                                    scene.instancesDirty = true;
                                }
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, true, false);
                            } else if constexpr (std::is_same_v<T, SetRenderLight>) {
                                const bool existed = scene.registry.Pool<RenderLight>().Contains(slot.entity);
                                if (!scene.registry.Add<RenderLight>(slot.entity, {cmd.light, cmd.revision}))
                                    return false;
                                if (!existed) {
                                    if (!scene.registry.Add<PreparedLight>(slot.entity, {}))
                                        return false;
                                    scene.lightDirty = true;
                                }
                                slot.revision = cmd.revision;
                                InvalidateDerived(scene, slot.entity, false, true);
                            } else if constexpr (std::is_same_v<T, RemoveRenderLight>) {
                                if (scene.registry.Pool<RenderLight>().Contains(slot.entity)) {
                                    scene.registry.Remove<RenderLight>(slot.entity);
                                    scene.registry.Remove<PreparedLight>(slot.entity);
                                    scene.lightDirty = true;
                                }
                                slot.revision = cmd.revision;
                            }
                        }
                        scene.lastChangedSequence = sequence;
                    } else if constexpr (std::is_same_v<T, CreateView>) {
                        views.emplace(cmd.id.index, CpuViewState{cmd.id, cmd.desc, 0});
                    } else if constexpr (std::is_same_v<T, UpdateView>) {
                        views.at(cmd.id.index) = {cmd.id, cmd.desc, cmd.revision};
                    } else if constexpr (std::is_same_v<T, DestroyView>) {
                        views.erase(cmd.id.index);
                    } else if constexpr (std::is_same_v<T, CreateViewport>) {
                        viewports.emplace(cmd.id.index, CpuViewportState{cmd.id, cmd.desc, 0});
                    } else if constexpr (std::is_same_v<T, ResizeViewport>) {
                        auto &viewport       = viewports.at(cmd.id.index);
                        viewport.desc.extent = cmd.extent;
                        viewport.revision    = cmd.revision;
                    } else if constexpr (std::is_same_v<T, DestroyViewport>) {
                        viewports.erase(cmd.id.index);
                    }
                    return true;
                },
                command);
        }
    };

    CpuSceneStore::CpuSceneStore() : storage(std::make_shared<Storage>())
    {
    }
    CpuSceneStore::~CpuSceneStore() = default;

    PacketApplyResult CpuSceneStore::Apply(const FramePacket &packet, const DeferredSceneBatch *deferred, bool acceptResources)
    {
        PacketApplyResult result;
        result.sequence = packet.sequence;
        if (IsFrozen()) {
            result.error = RendererError{RendererErrorCode::NOT_READY, "CPU frame borrowers are still active"};
            return result;
        }
        if (storage->failed) {
            result.error = RendererError{RendererErrorCode::NOT_READY, "CPU store failed; reconstruction is required"};
            return result;
        }
        if (packet.sequence == 0 || packet.sequence <= storage->lastSequence) {
            result.error = RendererError{RendererErrorCode::INVALID_PACKET, "Packet sequence must increase and be nonzero"};
            return result;
        }
        storage->lastSequence = packet.sequence;
        if (deferred && (deferred->sourceSequence == 0 || deferred->sourceSequence != storage->lastAppliedSequence)) {
            result.error = RendererError{RendererErrorCode::INVALID_PACKET, "Deferred batch does not match the latest applied frame"};
            return result;
        }
        if (!std::isfinite(packet.timeSeconds) || !std::isfinite(packet.deltaSeconds) || packet.deltaSeconds < 0 ||
            (!acceptResources && (!packet.extensions.empty() || !packet.featureCommands.empty()))) {
            result.error = RendererError{packet.extensions.empty() && packet.featureCommands.empty() ? RendererErrorCode::INVALID_PACKET
                                                                                                     : RendererErrorCode::UNSUPPORTED,
                                         "Invalid frame timing or unsupported frame extensions"};
            return result;
        }
        Preflight         preflight(storage->lifetimes);
        std::vector<bool> applyDeferred(deferred ? deferred->commands.size() : 0);
        std::vector<bool> apply(packet.commands.size());
        for (size_t i = 0; i < applyDeferred.size(); ++i) {
            applyDeferred[i] = preflight.CheckDeferred(deferred->commands[i], i, result);
            if (result.error) {
                result.retirements.clear();
                return result;
            }
        }
        for (size_t i = 0; i < packet.commands.size(); ++i) {
            if (acceptResources && std::holds_alternative<ResourceCpuReady>(packet.commands[i]))
                continue;
            apply[i] = preflight.Check(packet.commands[i], i, result);
            if (result.error) {
                result.retirements.clear();
                return result;
            }
        }
        const auto applyCommand = [&](const RenderCommand &command) {
            if (storage->ApplyCommand(command, packet.sequence))
                return true;
            storage->failed = true;
            result.error    = RendererError{RendererErrorCode::INTERNAL_ERROR, "Scene entity capacity exhausted"};
            result.retirements.clear();
            result.changedScenes.clear();
            return false;
        };
        for (size_t i = 0; i < applyDeferred.size(); ++i) {
            if (applyDeferred[i] &&
                !std::visit([&](const auto &action) { return applyCommand(RenderCommand{action}); }, deferred->commands[i].action))
                return result;
        }
        for (size_t i = 0; i < packet.commands.size(); ++i) {
            if (apply[i] && !applyCommand(packet.commands[i]))
                return result;
        }
        for (const auto &[key, life] : preflight.changed) {
            storage->lifetimes.insert_or_assign(key, life);
        }
        for (const auto &retirement : result.retirements) {
            if (const auto *scene = std::get_if<SceneId>(&retirement)) {
                std::erase_if(storage->lifetimes, [&](const auto &entry) {
                    return entry.first.kind == ObjectKind::ENTITY && entry.first.parent == scene->index &&
                           entry.first.parentGeneration == scene->generation;
                });
            }
        }
        for (const auto &[index, scene] : storage->scenes) {
            if (scene->lastChangedSequence == packet.sequence) {
                result.changedScenes.push_back(scene->id);
            }
        }
        storage->lastAppliedSequence = packet.sequence;
        if (deferred) {
            result.deferredSequence = deferred->sourceSequence;
            result.deferredCommands = deferred->commands.size();
        }
        return result;
    }

    bool CpuSceneStore::AcknowledgeRetirement(const CpuRetirement &retirement)
    {
        if (storage->failed || IsFrozen()) {
            return false;
        }
        return std::visit(
            [&](auto id) {
                const auto it = storage->lifetimes.find(Key(id));
                if (it == storage->lifetimes.end() || !it->second.pending || it->second.generation != Generation(id)) {
                    return false;
                }
                it->second.pending = false;
                return true;
            },
            retirement);
    }

    const CpuSceneState *CpuSceneStore::FindScene(SceneId id) const
    {
        const auto it = storage->scenes.find(id.index);
        return !storage->failed && it != storage->scenes.end() && it->second->id == id ? it->second.get() : nullptr;
    }

    const CpuViewState *CpuSceneStore::FindView(ViewId id) const
    {
        const auto it = storage->views.find(id.index);
        return !storage->failed && it != storage->views.end() && it->second.id == id ? &it->second : nullptr;
    }

    const CpuViewportState *CpuSceneStore::FindViewport(ViewportId id) const
    {
        const auto it = storage->viewports.find(id.index);
        return !storage->failed && it != storage->viewports.end() && it->second.id == id ? &it->second : nullptr;
    }

    const RenderResourceBinding *
    CpuSceneStore::FindMeshResourceBinding(RenderEntityRef entityRef, ResourceBindingSlot slot, uint64_t bindingRevision) const
    {
        const auto *scene  = FindScene(entityRef.scene);
        const auto *entity = scene ? scene->FindEntity(entityRef.entity) : nullptr;
        if (!entity || slot > ResourceBindingSlot::MATERIAL)
            return nullptr;
        const auto *mesh = scene->registry.Get<RenderMesh>(entity->entity);
        if (!mesh)
            return nullptr;
        const auto *binding = slot == ResourceBindingSlot::MESH ? &mesh->mesh : &mesh->material;
        return binding->bindingRevision == bindingRevision ? binding : nullptr;
    }

    CpuPrepareSelection CpuSceneStore::SelectPrepareInputs() const
    {
        CpuPrepareSelection                     selection;
        std::set<std::pair<uint32_t, uint32_t>> scenes;
        if (!storage->failed) {
            for (const auto &[index, view] : storage->views) {
                const auto *output = FindViewport(view.desc.output);
                const auto  extent = output ? (output->surface ? output->surface->extent : output->desc.extent) : Extent2D{};
                if (FindScene(view.desc.scene) && output && extent.width != 0 && extent.height != 0) {
                    selection.views.push_back(view.id);
                    scenes.emplace(view.desc.scene.index, view.desc.scene.generation);
                }
            }
        }
        for (const auto &[index, generation] : scenes) {
            selection.scenes.push_back({index, generation});
        }
        return selection;
    }

    bool CpuSceneStore::SetViewportSurface(ViewportId id, const SurfaceConfiguration &surface)
    {
        std::lock_guard lock(storage->freezeMutex);
        const auto      found = storage->viewports.find(id.index);
        if (storage->frozen || found == storage->viewports.end() || found->second.id != id)
            return false;
        found->second.surface = surface;
        return true;
    }

    bool CpuSceneStore::IsFailed() const
    {
        return storage->failed;
    }

    std::shared_ptr<const FrozenCpuFrame> CpuSceneStore::Freeze()
    {
        std::unique_lock lock(storage->freezeMutex);
        if (storage->failed || storage->frozen || storage->lastAppliedSequence == 0) {
            return {};
        }
        auto frame       = std::shared_ptr<FrozenCpuFrame>(new FrozenCpuFrame());
        frame->sequence  = storage->lastAppliedSequence;
        frame->selection = SelectPrepareInputs();
        auto skinning    = std::make_shared<std::vector<std::shared_ptr<const RenderSkinningData>>>();
        auto instances   = std::make_shared<std::vector<std::shared_ptr<const RenderInstanceData>>>();
        for (const auto &[index, scene] : storage->scenes) {
            scene->RebuildOrderedCaches();
            frame->scenes.push_back(scene.get());
            if (const auto *skinPool = scene->registry.TryPool<RenderSkinning>()) {
                for (const auto &entry : skinPool->DataArray()) {
                    if (entry.data && std::find(skinning->begin(), skinning->end(), entry.data) == skinning->end()) {
                        skinning->push_back(entry.data);
                    }
                }
            }
            if (const auto *instPool = scene->registry.TryPool<RenderInstances>()) {
                for (const auto &entry : instPool->DataArray()) {
                    if (entry.data && std::find(instances->begin(), instances->end(), entry.data) == instances->end()) {
                        instances->push_back(entry.data);
                    }
                }
            }
        }
        frame->skinning  = std::move(skinning);
        frame->instances = std::move(instances);
        for (auto id : frame->selection.views) {
            const auto &view     = *FindView(id);
            const auto &output   = *FindViewport(view.desc.output);
            const auto  extent   = output.surface ? output.surface->extent : output.desc.extent;
            const auto  format   = output.surface ? output.surface->format : output.desc.format;
            const auto  revision = output.surface ? output.surface->revision : output.revision;
            frame->views.push_back(
                {view, extent, format, revision, FindScene(view.desc.scene)->lastChangedSequence, output.desc.kind == ViewportKind::OFFSCREEN});
        }
        struct Lease {
            explicit Lease(std::shared_ptr<Storage> owner) : owner(std::move(owner))
            {
            }
            ~Lease()
            {
                {
                    std::lock_guard lock(owner->freezeMutex);
                    owner->frozen = false;
                }
                owner->unfrozen.notify_all();
            }
            std::shared_ptr<Storage> owner;
        };
        frame->lease    = std::make_shared<Lease>(storage);
        storage->frozen = true;
        return frame;
    }

    bool CpuSceneStore::IsFrozen() const
    {
        std::lock_guard lock(storage->freezeMutex);
        return storage->frozen;
    }

    void CpuSceneStore::WaitUntilUnfrozen() const
    {
        std::unique_lock lock(storage->freezeMutex);
        storage->unfrozen.wait(lock, [&] { return !storage->frozen; });
    }

} // namespace sky::aurora
