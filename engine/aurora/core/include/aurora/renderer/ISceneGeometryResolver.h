//
// Created on 2026/11/28.
//

#pragma once

#include <aurora/renderer/PreparedFrameTypes.h>
#include <span>
#include <variant>

namespace sky {
    struct TriangleMesh;
}

namespace sky::aurora {
    struct ResolvedSceneGeometry {
        PreparedDrawPacket                        instance;
        std::shared_ptr<const TriangleMesh>       geometry;
        std::shared_ptr<const RenderMaterialData> material;
    };
    using SceneGeometryResult = std::variant<RendererError, std::vector<ResolvedSceneGeometry>>;

    // Resolves exact frozen versions without GPU readiness or raster work; results own their CPU data.
    class ISceneGeometryResolver {
    public:
        virtual ~ISceneGeometryResolver()                                              = default;
        virtual SceneGeometryResult Resolve(std::span<const PreparedDrawPacket>) const = 0;
    };
} // namespace sky::aurora
