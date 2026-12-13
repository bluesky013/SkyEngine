//
// Created on 2026/11/28.
//

#pragma once

#include <aurora/renderer/RendererTypes.h>
#include <memory>
#include <variant>

namespace sky {
    struct TriangleMesh;
}

namespace sky::aurora {
    struct RenderResourcePayload;
    // LOD zero is independent of camera distance; successful results own all decoded positions.
    std::variant<RendererError, std::shared_ptr<const TriangleMesh>> DecodeRenderMeshGeometry(const RenderResourcePayload &,
                                                                                              uint32_t maxTriangles = 262144);
} // namespace sky::aurora
