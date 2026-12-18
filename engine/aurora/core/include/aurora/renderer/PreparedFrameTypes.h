#pragma once

#include <aurora/rdg/FrameExecutionTypes.h>
#include <aurora/renderer/RenderCommands.h>
#include <memory>

namespace sky::aurora {
    class ISceneGeometryResolver;

    // Freeze exact bindings/fallbacks before prepare and pin their versions in provider caches.
    // Finalize must not replace the mesh used for bounds/culling.
    struct PreparedDrawPacket {
        RenderEntityRef       entity;
        Matrix4               world = RenderIdentityMatrix();
        RenderResourceBinding mesh;
        RenderResourceBinding material;
        uint32_t              subMesh = 0;
        uint32_t              lod     = 0;
        uint64_t              tags    = 1;
        std::optional<AABB>   worldBounds;
        bool                  receiveShadow = true;
        uint32_t              skinning      = UINT32_MAX;
        uint32_t              instances     = UINT32_MAX;
        uint64_t              temporalReset = 0;
    };

    struct PreparedPointLight {
        RenderEntityRef entity;
        Vector3         position;
        RenderLightDesc light;
    };

    struct PreparedViewData {
        ViewId                                                                        id;
        ViewDesc                                                                      view;
        uint64_t                                                                      sceneRevision = 0;
        std::vector<PreparedDrawPacket>                                               draws;
        std::vector<PreparedPointLight>                                               lights;
        std::vector<PreparedDrawPacket>                                               shadowCasters;
        std::shared_ptr<const std::vector<std::shared_ptr<const RenderSkinningData>>> skinning;
        std::shared_ptr<const std::vector<std::shared_ptr<const RenderInstanceData>>> instances;
        std::vector<PreparedDrawPacket>                                               sceneGeometry;
        std::vector<PreparedPointLight>                                               sceneLights;
    };

    enum class PreparedDrawList : uint8_t { VISIBLE, SHADOW_CASTERS, END };

    // Geometry and typed material values are owned until the frame retires.
    struct ResolvedRasterDraw {
        RasterDraw                                draw;
        Matrix4                                   world = RenderIdentityMatrix();
        RenderMaterialParameters                  material;
        bool                                      receiveShadow = true;
        RenderEntityRef                           entity;
        std::shared_ptr<const RenderSkinningData> skinning;
        std::shared_ptr<const RenderInstanceData> instances;
        uint32_t                                  subMesh = 0;
        std::optional<AABB>                       worldBounds;
    };

    struct PreparedFrame {
        uint64_t                                                    packetSequence = 0;
        double                                                      timeSeconds    = 0;
        float                                                       deltaSeconds   = 0;
        std::vector<PreparedViewData>                               views;
        std::vector<FrameExtensionPayload>                          extensions;
        std::shared_ptr<const std::vector<ResolvedResourceBinding>> resources;
    };

    struct FrameOutputInfo {
        ViewportId  viewport;
        uint64_t    surfaceRevision = 0;
        Extent2D    extent{1, 1}; // actual acquired/output extent
        PixelFormat format = PixelFormat::RGBA8_UNORM;
    };

    class ISceneRenderExtension;
    struct SceneRenderExtensionInput {
        Name                                   scene;
        std::shared_ptr<ISceneRenderExtension> extension;
    };

    // Provider build-context storage owns native outputs/uploads/pins for this lease.
    // Freeze transfers recording/GPU retention to the backend plan.
    struct FrameBuildInputs {
        std::shared_ptr<const PreparedFrame>   prepared;
        DeviceFrameLease                       lease;
        std::vector<FrameOutputInfo>           outputs;
        std::vector<SceneRenderExtensionInput> sceneExtensions;
        std::shared_ptr<const ISceneGeometryResolver> sceneGeometry;
    };

} // namespace sky::aurora
