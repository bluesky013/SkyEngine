#pragma once

#include "scene/DeferredSceneCommands.h"
#include <aurora/renderer/RenderCommands.h>
#include <aurora/rhi/SwapChain.h>
#include <core/ecs/EntityRegistry.h>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace sky::aurora {

    class FrozenCpuFrame;

    // Shared source components (created on every RenderEntity).
    struct RenderTransform {
        Matrix4  world    = RenderIdentityMatrix();
        uint64_t revision = 0;
    };
    struct RenderVisibility {
        uint64_t mask            = ~uint64_t{0};
        uint64_t tags            = 1;
        uint64_t temporalReset   = 0;
        float    minDrawDistance = 0.f;
        float    maxDrawDistance = 0.f;
        uint64_t revision        = 0;
    };

    // Archetype source components (attached only to entities carrying that capability).
    struct RenderMesh {
        RenderResourceBinding mesh;
        RenderResourceBinding material;
        uint32_t              subMesh       = 0;
        bool                  castShadow    = false;
        bool                  receiveShadow = false;
        uint64_t              revision      = 0;
    };
    struct RenderSkinning {
        std::shared_ptr<const RenderSkinningData> data;
        uint64_t                                  revision = 0;
    };
    struct RenderInstances {
        std::shared_ptr<const RenderInstanceData> data;
        uint64_t                                  revision = 0;
    };
    struct RenderLight {
        RenderLightDesc value;
        uint64_t        revision = 0;
    };

    // Derived archetype components (auto-maintained with their source pool; written only by Prepare).
    struct PreparedMesh {
        struct Value {
            Matrix4                                    world = RenderIdentityMatrix();
            RenderResourceBinding                      mesh;
            RenderResourceBinding                      material;
            uint64_t                                   visibilityMask = 0;
            uint64_t                                   tags           = 0;
            uint32_t                                   subMesh        = 0;
            bool                                       castShadow     = false;
            bool                                       receiveShadow  = false;
            uint64_t                                   temporalReset   = 0;
            float                                      minDrawDistance = 0.f;
            float                                      maxDrawDistance = 0.f;
            std::shared_ptr<const RenderSkinningData>  skinning;
            std::shared_ptr<const RenderInstanceData>  instances;
            std::shared_ptr<const ResourceVersionData> selectedMesh;
            std::shared_ptr<const ResourceVersionData> selectedMaterial;
            std::optional<AABB>                        worldBounds;
        } value;
        uint64_t sourceRevision   = 0;
        uint64_t preparedSequence = 0;
        bool     valid            = false;
    };

    struct PreparedLight {
        struct Value {
            Vector3             position;
            RenderLightDesc     light;
            uint64_t            visibilityMask = 0;
            std::optional<AABB> lightBounds;
        } value;
        uint64_t sourceRevision   = 0;
        uint64_t preparedSequence = 0;
        bool     valid            = false;
    };

    struct RenderEntitySlot {
        RenderEntityId id;
        EntityId       entity   = INVALID_ENTITY;
        uint64_t       revision = 0;
        bool           alive    = false;
    };

    struct CpuSceneState {
        SceneId                       id;
        SceneDesc                     desc;
        uint64_t                      lastChangedSequence = 0;
        EntityRegistry                registry;
        std::vector<RenderEntitySlot> entitySlots;
        std::vector<RenderEntityId>   entityToExternal;
        uint32_t                      liveEntityCount = 0;

        // Deterministic entity-order caches sorted by RenderEntityId::index; rebuilt lazily on Freeze().
        std::vector<EntityId> orderedAll;
        std::vector<EntityId> orderedMeshes;
        std::vector<EntityId> orderedLights;
        std::vector<EntityId> orderedSkinned;
        std::vector<EntityId> orderedInstanced;
        bool                  allDirty       = false;
        bool                  meshDirty      = false;
        bool                  lightDirty     = false;
        bool                  skinningDirty  = false;
        bool                  instancesDirty = false;

        const RenderEntitySlot *FindEntity(RenderEntityId entity) const;
        RenderEntityId          ExternalId(EntityId entity) const;
        uint64_t                EntityRevision(EntityId entity) const;
        void                    RebuildOrderedCaches();
    };

    struct CpuViewState {
        ViewId   id;
        ViewDesc desc;
        uint64_t revision = 0;
    };

    struct CpuViewportState {
        ViewportId                          id;
        ViewportDesc                        desc;
        uint64_t                            revision = 0;
        std::optional<SurfaceConfiguration> surface;
    };

    enum class CommandSkipReason : uint8_t { STALE_HANDLE, STALE_REVISION, RETIREMENT_PENDING };
    enum class CommandSource : uint8_t { PACKET, DEFERRED };
    struct SkippedRenderCommand {
        size_t            commandIndex = 0;
        CommandSkipReason reason       = CommandSkipReason::STALE_HANDLE;
        CommandSource     source       = CommandSource::PACKET;
    };

    // CPU removal only; the coordinator must retire borrowers/GPU/presentation before publishing a destroy acknowledgement.
    using CpuRetirement = std::variant<SceneId, RenderEntityRef, ViewId, ViewportId>;

    struct PacketApplyResult {
        uint64_t                          sequence = 0;
        std::optional<RendererError>      error;
        std::vector<SkippedRenderCommand> skipped;
        std::vector<CpuRetirement>        retirements;
        std::vector<SceneId>              changedScenes;
        uint64_t                          deferredSequence = 0;
        size_t                            deferredCommands = 0;
        bool                              Succeeded() const
        {
            return !error.has_value();
        }
    };

    struct CpuPrepareSelection {
        std::vector<SceneId> scenes;
        std::vector<ViewId>  views;
    };

    // Structural mutations and raw queries belong to the coordinator; kernels receive restricted frozen contexts.
    class CpuSceneStore {
    public:
        bool SetViewportSurface(ViewportId, const SurfaceConfiguration &);
        CpuSceneStore();
        ~CpuSceneStore();
        CpuSceneStore(const CpuSceneStore &)                     = delete;
        CpuSceneStore          &operator=(const CpuSceneStore &) = delete;
        PacketApplyResult       Apply(const FramePacket &packet, const DeferredSceneBatch *deferred = nullptr, bool acceptResources = false);
        bool                    AcknowledgeRetirement(const CpuRetirement &retirement);
        const CpuSceneState    *FindScene(SceneId id) const;
        const CpuViewState     *FindView(ViewId id) const;
        const CpuViewportState *FindViewport(ViewportId id) const;
        // Domain-level mesh resource queries so runtime/catalog never touch internal EntityRegistry storage.
        const RenderResourceBinding *FindMeshResourceBinding(RenderEntityRef entity, ResourceBindingSlot slot, uint64_t bindingRevision) const;
        template <typename Fn>
        void ForEachMeshEntity(SceneId sceneId, Fn &&fn) const
        {
            const auto *scene = FindScene(sceneId);
            if (!scene)
                return;
            const auto *meshPool = scene->registry.TryPool<RenderMesh>();
            if (!meshPool)
                return;
            const auto &entities = meshPool->EntityArray();
            const auto &meshes   = meshPool->DataArray();
            for (size_t i = 0; i < entities.size(); ++i)
                fn(scene->ExternalId(entities[i]), meshes[i]);
        }
        CpuPrepareSelection     SelectPrepareInputs() const;
        bool                    IsFailed() const;
        std::shared_ptr<const FrozenCpuFrame> Freeze();
        bool                                  IsFrozen() const;
        void                                  WaitUntilUnfrozen() const;

    private:
        struct Storage;
        std::shared_ptr<Storage> storage;
    };

} // namespace sky::aurora

SKY_TYPE_TAG(sky::aurora::RenderTransform, "sky.aurora.renderer.RenderTransform")
SKY_TYPE_TAG(sky::aurora::RenderVisibility, "sky.aurora.renderer.RenderVisibility")
SKY_TYPE_TAG(sky::aurora::RenderMesh, "sky.aurora.renderer.RenderMesh")
SKY_TYPE_TAG(sky::aurora::RenderSkinning, "sky.aurora.renderer.RenderSkinning")
SKY_TYPE_TAG(sky::aurora::RenderInstances, "sky.aurora.renderer.RenderInstances")
SKY_TYPE_TAG(sky::aurora::RenderLight, "sky.aurora.renderer.RenderLight")
SKY_TYPE_TAG(sky::aurora::PreparedMesh, "sky.aurora.renderer.PreparedMesh")
SKY_TYPE_TAG(sky::aurora::PreparedLight, "sky.aurora.renderer.PreparedLight")
