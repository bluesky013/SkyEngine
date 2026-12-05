//
// Created on 2026/11/28.
//

#pragma once

#include "SceneGiGeometry.h"
#include "SceneGiPass.h"
#include "SceneVctRenderer.h"
#include <array>
#include <aurora/pipeline/SceneGi.h>
#include <aurora/renderer/IRenderFeature.h>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace sky {
    class IFileSystem;
}

namespace sky::aurora {
    class PassResourceBindings;
    class ShaderFileSystem;
    class SceneGiRenderer {
    public:
        struct Requirements {
            bool probes = false, vct = false, cachedVct = false;
        };
        FrameOperationResult
        Prepare(FrameFeaturePrepareContext &, ShaderFileSystem &, IFileSystem *, std::span<const ViewportId> outputs, const Requirements &);
        FrameOperationResult Build(FrameGraphBuildContext &,
                                   const PreparedViewData &,
                                   const SceneGiSettings &,
                                   GraphImageHandle      fallback,
                                   PassResourceBindings &bindings,
                                   bool                  hasDraws);
        void                 Reset();
        void                 OnFrameSubmitted(uint64_t sequence);

    private:
        // Immutable host-visible upload sources, shared by exact mesh version.
        struct MeshStaging {
            std::weak_ptr<const SceneGiMesh> mesh;
            BufferPtr                        nodes, triangles;
            uint64_t                         nodeBytes = 0, triangleBytes = 0;
        };
        // Only accepted same-queue contents are a valid diff/repack baseline; pending is a proposal.
        struct GpuGeometry {
            void                                   OnFrameSubmitted(uint64_t sequence);
            BufferPtr                              nodes, triangles, instances, transforms;
            std::shared_ptr<const SceneGiGeometry> committed, pending;
            std::shared_ptr<GpuGeometry>           previous;
            uint64_t                               pendingSequence = 0;
        };
        // Staging represents data; the shared GPU allocation can still contain an older committed snapshot.
        struct PreparedGeometry {
            SceneId                                         scene;
            BufferPtr                                       nodes, instances, emptyTriangles, transforms;
            std::shared_ptr<const SceneGiGeometry>          data;
            std::vector<std::shared_ptr<const MeshStaging>> meshes;
            std::shared_ptr<GpuGeometry>                    gpu;
        };
        struct ProbeHistory {
            struct Progress {
                uint32_t next = 0, cursor = 0, refreshRemaining = 0;
            };
            void OnFrameSubmitted(uint64_t sequence);
            // Build proposes progress; only an accepted submission replaces committed progress.
            Progress                            committed, pending;
            uint64_t                            pendingSequence = 0;
            std::array<FramePersistentImage, 2> irradiance, distance;
            bool                                allocated = false;
        };
        struct History {
            bool                                    RequiresReset(SceneId newScene, const SceneGiSettings &newSettings) const;
            SceneGiSettings                         settings;
            SceneId                                 scene;
            uint64_t                                lastUse = 0;
            ProbeHistory                            probes;
            std::shared_ptr<const PreparedGeometry> geometry;
            SceneVctRenderer                        vct;
        };
        struct Programs {
            bool                       IsReady(SceneGiMethod method) const;
            ShaderPtr                  trace, irradiance, visibility, cacheVisibility, cacheTrace;
            SceneVctRenderer::Programs vct;
        };
        struct ProbeImages {
            GraphImageHandle irradiance, distance;
        };
        void                        BeginFrame(uint64_t sequence);
        FrameOperationResult        PreparePrograms(FrameFeaturePrepareContext &, ShaderFileSystem &, IFileSystem *, const Requirements &);
        FrameOperationResult        PrepareGeometry(FrameFeaturePrepareContext &, std::span<const ViewportId> outputs);
        static FrameOperationResult PrepareGpuGeometry(FrameFeaturePrepareContext &, PreparedGeometry &, const PreparedGeometry *previous);
        FrameOperationResult        BuildProbes(FrameGraphBuildContext &,
                                                History &,
                                                shared::SceneGiParams &,
                                                PassResourceBindings &,
                                                GraphImageHandle fallback,
                                                bool             cacheChanged,
                                                ProbeImages &);
        static FrameOperationResult UploadGeometry(FrameGraphBuildContext &, const PreparedGeometry &, PassResourceBindings &, bool transforms);
        Programs                    programs;
        // Rejected settings, removals and allocations must not replace accepted view history.
        std::map<std::pair<uint32_t, uint32_t>, History>                  histories, pendingHistories;
        uint64_t                                                          pendingSequence = 0;
        SamplerPtr                                                        sampler;
        SceneGiGeometryCache                                              geometryCache;
        std::map<const SceneGiMesh *, std::shared_ptr<const MeshStaging>> meshStaging;
    };
} // namespace sky::aurora
