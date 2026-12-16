#pragma once

#include <algorithm>
#include <aurora/renderer/RenderResourceTypes.h>
#include <aurora/renderer/RendererTypes.h>
#include <aurora/renderer/streaming/TextureStreamingTypes.h>
#include <aurora/resource/Skin.h>
#include <cmath>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

namespace sky::aurora {
    class IFrameGraphFeature;
    class ISceneRenderExtension;

    enum class RenderLightKind : uint8_t { POINT, DIRECTIONAL, SPOT, END };
    struct RenderLightDesc {
        Vector3         color{1, 1, 1};
        float           intensity = 0;
        float           range     = 0;
        RenderLightKind kind      = RenderLightKind::POINT;
        Vector3         direction{0, 0, -1};
        float           innerConeAngle = 0, outerConeAngle = 0.785398f;
        bool            castShadow = false;
        RenderLightUnit unit       = RenderLightUnit::LEGACY_RELATIVE;

        bool operator==(const RenderLightDesc &) const = default;
    };

    struct RenderSkinningData {
        SkinBindingKey binding;
        Uuid           worldEpoch;
        Uuid           instanceGeneration;
        uint64_t       poseRevision = 0;
        // Each slot stores its transform followed by its inverse transpose.
        std::vector<Matrix4> matrices;
        AABB                 bounds;
    };

    struct RenderVisibilityDesc {
        uint64_t mask          = ~uint64_t{0};
        uint64_t tags          = 1;
        uint64_t temporalReset = 0;

        bool operator==(const RenderVisibilityDesc &) const = default;
    };

    struct RenderMeshDesc {
        RenderResourceBinding mesh;
        RenderResourceBinding material;
        uint32_t              subMesh       = 0;
        bool                  castShadow    = false;
        bool                  receiveShadow = false;

        bool operator==(const RenderMeshDesc &other) const
        {
            return mesh.resource == other.mesh.resource && mesh.bindingRevision == other.mesh.bindingRevision &&
                   material.resource == other.material.resource && material.bindingRevision == other.material.bindingRevision &&
                   subMesh == other.subMesh && castShadow == other.castShadow && receiveShadow == other.receiveShadow;
        }
    };

    inline bool IsValidRenderTransform(const Matrix4 &m)
    {
        return std::all_of(std::begin(m.v), std::end(m.v), [](float v) { return std::isfinite(v); }) && m.v[3] == 0 && m.v[7] == 0 && m.v[11] == 0 &&
               m.v[15] == 1;
    }

    inline bool IsValidRenderLight(const RenderLightDesc &l)
    {
        return std::isfinite(l.color.x) && std::isfinite(l.color.y) && std::isfinite(l.color.z) && l.color.x >= 0 && l.color.y >= 0 &&
               l.color.z >= 0 && std::isfinite(l.intensity) && l.intensity >= 0 && std::isfinite(l.range) && l.range >= 0 &&
               (l.unit != RenderLightUnit::PHOTOMETRIC || l.intensity <= 1.e9f) && l.kind < RenderLightKind::END && l.unit < RenderLightUnit::END &&
               std::isfinite(l.direction.x) && std::isfinite(l.direction.y) && std::isfinite(l.direction.z) && std::isfinite(l.innerConeAngle) &&
               std::isfinite(l.outerConeAngle) && l.innerConeAngle >= 0 && l.innerConeAngle <= l.outerConeAngle && l.outerConeAngle < 1.5707964f;
    }

    inline bool IsValidRenderSkinning(const RenderSkinningData &skin, const RenderMeshDesc *mesh = nullptr)
    {
        const auto &key = skin.binding;
        if ((mesh != nullptr && mesh->mesh.resource.product != key.mesh) || !key.mesh || !key.skin || !key.skeleton || !key.meshRevision ||
            !key.skinRevision || !key.skeletonRevision || !key.skeletonLayout || !key.meshGeneration || !key.skinGeneration ||
            !key.skeletonGeneration || !skin.worldEpoch || !skin.instanceGeneration || !skin.poseRevision || skin.matrices.empty() ||
            skin.matrices.size() > 512 || skin.matrices.size() % 2 || !IsValidRenderResourceMetadata({.bounds = skin.bounds})) {
            return false;
        }
        for (const auto &matrix : skin.matrices) {
            if (!std::all_of(std::begin(matrix.v), std::end(matrix.v), [](float value) { return std::isfinite(value); })) {
                return false;
            }
        }
        return true;
    }

    struct CreateScene {
        SceneId   id;
        SceneDesc desc;
    };
    struct DestroyScene {
        SceneId id;
    };
    struct CreateRenderEntity {
        RenderEntityRef                           id;
        Matrix4                                   world      = RenderIdentityMatrix();
        RenderVisibilityDesc                      visibility = {};
        std::optional<RenderMeshDesc>             mesh;
        std::shared_ptr<const RenderSkinningData> skinning;
        std::optional<RenderLightDesc>            light;
    };
    inline bool IsValidCreateRenderEntity(const CreateRenderEntity &cmd)
    {
        if (!IsValidRenderTransform(cmd.world))
            return false;
        if (cmd.light && !IsValidRenderLight(*cmd.light))
            return false;
        if (cmd.skinning && (!cmd.mesh || !IsValidRenderSkinning(*cmd.skinning, &*cmd.mesh)))
            return false;
        return true;
    }

    // All Set/Remove/Update/Resize revisions increase strictly per handle generation; zero is reserved for creation.
    struct SetRenderTransform {
        RenderEntityRef id;
        Matrix4         world    = RenderIdentityMatrix();
        uint64_t        revision = 0;
    };
    struct SetRenderVisibility {
        RenderEntityRef      id;
        RenderVisibilityDesc visibility = {};
        uint64_t             revision   = 0;
    };
    struct SetRenderMesh {
        RenderEntityRef id;
        RenderMeshDesc  mesh;
        uint64_t        revision = 0;
    };
    struct RemoveRenderMesh {
        RenderEntityRef id;
        uint64_t        revision = 0;
    };
    struct SetRenderSkinning {
        RenderEntityRef                           id;
        std::shared_ptr<const RenderSkinningData> skinning;
        uint64_t                                  revision = 0;
    };
    struct RemoveRenderSkinning {
        RenderEntityRef id;
        uint64_t        revision = 0;
    };
    struct SetRenderLight {
        RenderEntityRef id;
        RenderLightDesc light;
        uint64_t        revision = 0;
    };
    struct RemoveRenderLight {
        RenderEntityRef id;
        uint64_t        revision = 0;
    };
    struct DestroyRenderEntity {
        RenderEntityRef id;
    };
    struct CreateView {
        ViewId   id;
        ViewDesc desc;
    };
    struct UpdateView {
        ViewId   id;
        ViewDesc desc;
        uint64_t revision = 0;
    };
    struct DestroyView {
        ViewId id;
    };
    struct CreateViewport {
        ViewportId   id;
        ViewportDesc desc;
    };
    struct ResizeViewport {
        ViewportId id;
        Extent2D   extent;
        uint64_t   revision = 0;
    };
    struct DestroyViewport {
        ViewportId id;
    };
    struct ResourceCpuReady {
        RenderResourcePayload payload;
    };

    // Encoded resources use logical IDs/revisions, never RHI pointers.
    struct FrameExtensionPayload {
        Name                           feature;
        std::vector<uint8_t>           bytes;
        std::vector<ViewportId>        outputs;
        std::vector<RenderResourceKey> resources;
        bool                           requireSceneGeometry         = false;
        bool                           conservativeRasterVisibility = false;
    };

    struct RegisterRenderFeature {
        RenderFeatureId                     id;
        Name                                name;
        std::shared_ptr<IFrameGraphFeature> feature;
    };
    struct SetRenderFeatureEnabled {
        RenderFeatureId id;
        bool            enabled = true;
    };
    struct RetireRenderFeature {
        RenderFeatureId id;
    };
    struct RegisterSceneExtension {
        RenderFeatureId                        id;
        RenderFeatureId                        scene;
        std::shared_ptr<ISceneRenderExtension> extension;
    };
    struct RetireSceneExtension {
        RenderFeatureId id;
        RenderFeatureId scene;
    };
    using RenderFeatureCommand =
        std::variant<RegisterRenderFeature, SetRenderFeatureEnabled, RetireRenderFeature, RegisterSceneExtension, RetireSceneExtension>;

    using RenderCommand = std::variant<CreateScene,
                                       DestroyScene,
                                       CreateRenderEntity,
                                       SetRenderTransform,
                                       SetRenderVisibility,
                                       SetRenderMesh,
                                       RemoveRenderMesh,
                                       SetRenderSkinning,
                                       RemoveRenderSkinning,
                                       SetRenderLight,
                                       RemoveRenderLight,
                                       DestroyRenderEntity,
                                       CreateView,
                                       UpdateView,
                                       DestroyView,
                                       CreateViewport,
                                       ResizeViewport,
                                       DestroyViewport,
                                       ResourceCpuReady>;

    struct FramePacket {
        // Nonzero and strictly increasing per renderer; accepted packets/commands apply FIFO.
        // Retry the same packet on BUSY; async failures report this sequence.
        uint64_t                           sequence     = 0;
        double                             timeSeconds  = 0;
        float                              deltaSeconds = 0;
        std::vector<RenderCommand>         commands;
        std::vector<FrameExtensionPayload> extensions;
        std::vector<RenderFeatureCommand>  featureCommands;
        // Drop standalone ownership; queued frames and uploads retain their exact versions.
        std::vector<RenderResourceKey> releasedResources;
        std::vector<ViewportId>             readbacks; // Owned offscreen pixels are delivered after this frame's GPU completion.
        // Additive registration of newly discovered streamable texture sources across all scene bridges.
        std::vector<StreamingTextureSource> streamingSources;

        FramePacket()                               = default;
        FramePacket(FramePacket &&)                 = default;
        FramePacket &operator=(FramePacket &&)      = default;
        FramePacket(const FramePacket &)            = delete;
        FramePacket &operator=(const FramePacket &) = delete;
    };

    struct ViewportReadback {
        uint64_t             sequence = 0;
        ViewportId           viewport;
        Extent2D             extent;
        PixelFormat          format = PixelFormat::UNDEFINED;
        std::vector<uint8_t> bytes;
    };

    using RendererEvent = std::variant<PacketApplied,
                                       FrameCompleted,
                                       ViewportReadback,
                                       SceneDestroyed,
                                       ScenePrepareFailed,
                                       EntityDestroyed,
                                       ViewDestroyed,
                                       ViewportDestroyed,
                                       ViewportFailed,
                                       ResourceStateChanged,
                                       RenderFeatureRetired,
                                       RendererStopped,
                                       RendererFailure>;

} // namespace sky::aurora
