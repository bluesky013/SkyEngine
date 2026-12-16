//
// Created on 2026/10/16.
//

#pragma once

#include "prepare/ScenePrepareScheduler.h"
#include <aurora/renderer/PreparedFrameTypes.h>

namespace sky::aurora {
    struct PreparedSceneProgram {
        CpuPrepareProgram                         work;
        PreparedFrame                             frame;
        // Maps each view extract SystemId to its index in frame.views.
        std::vector<std::pair<SystemId, size_t>>  viewSystems;
        std::vector<std::pair<SystemId, SceneId>> sceneSystems;
    };

    std::variant<RendererError, PreparedSceneProgram>                 BuildPreparedSceneProgram(const FrozenCpuFrame &,
                                                                                                std::shared_ptr<const std::vector<ResolvedResourceBinding>>,
                                                                                                size_t                      rowsPerChunk        = 256,
                                                                                                std::span<const SceneId>    paused              = {},
                                                                                                std::span<const ViewportId> geometryOutputs     = {},
                                                                                                std::span<const ViewportId> conservativeOutputs = {},
                                                                                                uint32_t                    meshLodBias         = 0);
    std::variant<RendererError, std::shared_ptr<const PreparedFrame>> CollectPreparedScene(const PreparedSceneProgram &, const PrepareResult &);
} // namespace sky::aurora
