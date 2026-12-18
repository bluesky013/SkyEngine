//
// Created on 2026/12/06.
//

#pragma once

#include "TsaaPass.h"
#include <aurora/pipeline/SceneTsaa.h>
#include <aurora/renderer/IRenderFeature.h>
#include <map>
#include <memory>
#include <unordered_map>

namespace sky {
    class IFileSystem;
}
namespace sky::aurora {
    struct ShaderResources;
    class SceneMaterialReflectionCache;
    class SceneTsaaRenderer {
        struct Storage;
        struct Version;

    public:
        // Consumed within BuildView; GPU draws retain uploaded pose buffers, not CPU snapshots.
        struct Session {
            std::shared_ptr<Version>       current;
            std::shared_ptr<const Version> previous;
            Matrix4                        projection;
            Matrix4                        rasterViewProjection;
            shared::TsaaParams             params;
            GraphImageHandle               motion;
            bool                           unknownMotion = false;
        };
        FrameOperationResult              Prepare(FrameFeaturePrepareContext &, const ShaderResources &);
        std::variant<FrameError, Session> Begin(FrameGraphBuildContext &,
                                                const PreparedViewData &,
                                                const FrameRenderTarget &,
                                                const SceneTsaaSettings &,
                                                PixelFormat,
                                                RenderExposureMode);
        using SkinningUploadCache = std::unordered_map<const RenderSkinningData *, RasterBufferRange>;
        using InstanceUploadCache = std::unordered_map<const RenderInstanceData *, RasterBufferRange>;
        FrameOperationResult Motion(FrameGraphBuildContext &,
                                    const PreparedViewData &,
                                    Session &,
                                    GraphImageHandle                    depth,
                                    std::span<const ResolvedRasterDraw> opaque,
                                    SkinningUploadCache                *skinningCache       = nullptr,
                                    SceneMaterialReflectionCache       *materialSchemaCache = nullptr,
                                    InstanceUploadCache                *instanceCache       = nullptr);
        std::variant<FrameError, GraphImageHandle> Resolve(FrameGraphBuildContext &,
                                                           Session &,
                                                           GraphImageHandle color,
                                                           GraphImageHandle depth,
                                                           GraphImageHandle reactive,
                                                           bool             unknownResponse,
                                                           bool             detachDisplayOutput = false);
        void Disable(uint64_t sequence, ViewId);
        void OnFrameSubmitted(uint64_t);
        void OnFrameDiscarded(uint64_t);
        void OnViewDestroyed(ViewId);
        void OnSceneDestroyed(SceneId);
        void Reset();

    private:
        using ViewKey   = std::pair<uint32_t, uint32_t>;
        using ObjectKey = std::pair<uint32_t, uint32_t>;
        struct Object {
            PreparedDrawPacket                        draw;
            std::shared_ptr<const RenderSkinningData> skin;
            std::shared_ptr<const RenderInstanceData> instances;
        };
        struct Storage {
            FramePersistentImage color, depth;
            ViewKey              owner;
            FrameContextIdentity context;
            Extent2D             extent;
            PixelFormat          format;
            uint64_t             bytes = 0;
            bool                 Borrowed() const
            {
                return color.HasBorrowers() || depth.HasBorrowers();
            }
        };
        struct Version {
            std::shared_ptr<Storage>    storage;
            ViewDesc                    view;
            ViewId                      id;
            Matrix4                     mapping, viewProjection;
            RenderExposureMode          units;
            uint64_t                    sequence        = 0;
            uint64_t                    surfaceRevision = 0;
            uint64_t                    snapshotBytes   = 0;
            uint32_t                    phase           = 0;
            SceneTsaaSettings           settings;
            std::map<ObjectKey, Object> objects;
        };
        std::variant<FrameError, std::shared_ptr<Storage>>               Allocate(FrameGraphBuildContext &, ViewKey, Extent2D, PixelFormat);
        void                                                             ReclaimUnusedStorage();
        void                                                             ReclaimDeadStorage();
        std::map<ViewKey, std::shared_ptr<const Version>>                accepted;
        std::map<std::pair<uint64_t, ViewKey>, std::shared_ptr<Version>> pending;
        std::map<ViewKey, uint64_t>                                      published;
        std::vector<std::shared_ptr<Storage>>                            pool;
        ShaderPtr                                                        resolve, sharpen, debug, statistics;
        SamplerPtr                                                       pointClampSampler;
        RendererInfo                                                     info;
        std::optional<FrameContextIdentity>                              activeContext;
        uint64_t                                                         poolBytes = 0;
        // Logical allocation peaks survive frame failure, reclamation and Reset for this renderer's lifetime.
        uint64_t                  historyBytesHighWater = 0, historySlotsHighWater = 0, snapshotBytesHighWater = 0;
        static constexpr uint64_t MAX_HISTORY_BYTES  = 512ull * 1024 * 1024;
        static constexpr uint64_t MAX_SNAPSHOT_BYTES = 64ull * 1024 * 1024;
        static constexpr size_t   MAX_VIEWS          = 64;
        static constexpr size_t   MAX_OBJECTS        = 16384;
    };
} // namespace sky::aurora
