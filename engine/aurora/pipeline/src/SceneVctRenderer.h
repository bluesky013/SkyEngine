//
// Created on 2026/11/29.
//

#pragma once

#include "SceneGiPass.h"
#include <array>
#include <aurora/pipeline/SceneGi.h>
#include <aurora/renderer/IRenderFeature.h>
#include <memory>
#include <vector>

namespace sky::aurora {
    class PassResourceBindings;
    struct SceneGiGeometry;
    struct SceneVctRegions {
        std::vector<Rect2D> rectangles;
        uint32_t            voxels = 0;
        bool                full   = false;
    };
    Extent2D        SceneVctAtlasExtent(uint32_t resolution);
    SceneVctRegions BuildSceneVctRegions(const SceneGiSettings &, const SceneGiGeometry *previous, const SceneGiGeometry &current);

    class SceneVctRenderer {
    public:
        using RadianceImages = std::array<GraphImageHandle, 7>;
        struct Programs {
            ShaderPtr voxelize, relight, filter;
        };
        bool HasContentChanges(const SceneGiSettings &, const std::shared_ptr<const SceneGiGeometry> &, const shared::SceneGiParams &) const;
        bool NeedsUpdate(const SceneGiSettings &, const std::shared_ptr<const SceneGiGeometry> &, const shared::SceneGiParams &) const;
        FrameOperationResult Build(FrameGraphBuildContext &,
                                   const SceneGiSettings &,
                                   std::shared_ptr<const SceneGiGeometry>,
                                   shared::SceneGiParams &,
                                   const PassResourceBindings &resources,
                                   const Programs &,
                                   RadianceImages &images);
        void                 OnFrameSubmitted(uint64_t sequence);

    private:
        struct Snapshot {
            uint64_t                               sequence = 0;
            SceneGiSettings                        settings;
            shared::SceneGiParams                  lighting{};
            std::shared_ptr<const SceneGiGeometry> geometry;
        };
        FramePersistentImage                surface;
        std::array<FramePersistentImage, 7> radiance;
        uint32_t                            allocatedResolution = 0;
        Snapshot                            committed, pending;
    };
} // namespace sky::aurora
