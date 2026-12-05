//
// Created on 2026/11/29.
//
#pragma once

#include <aurora/renderer/ISceneGeometryResolver.h>
#include <core/async/ThreadPool.h>
#include <core/shapes/AABB.h>
#include <map>
#include <tuple>

namespace sky::aurora {
    using SceneGiInstanceKey = std::tuple<uint32_t, uint32_t, uint32_t, uint32_t, uint32_t>;
    SceneGiInstanceKey GetSceneGiInstanceKey(const PreparedDrawPacket &);

    struct SceneGiMesh {
        AABB                 bounds;
        std::vector<Vector4> nodes, triangles;
        uint32_t             sourceTriangles = 0;
    };
    struct SceneGiInstance {
        PreparedDrawPacket                 source;
        std::shared_ptr<const SceneGiMesh> mesh;
        Vector3                            albedo;
        Matrix4                            inverse;
        AABB                               bounds;
    };
    struct SceneGiGeometry {
        std::vector<SceneGiInstance>                    contributors;
        std::vector<std::shared_ptr<const SceneGiMesh>> meshes;
        std::vector<Vector4>                            nodes, instances, transforms;
        uint32_t                                        nodeCount = 0, triangleCount = 0;
    };
    struct SceneGiGeometryStats {
        uint32_t resolvedInstances = 0, builtMeshes = 0, builtTriangles = 0, changedInstances = 0;
        double   meshMilliseconds = 0, instanceMilliseconds = 0;
    };
    using SceneGiGeometryResult = std::variant<RendererError, std::shared_ptr<const SceneGiGeometry>>;

    // Immutable snapshots own exact versions; the bounded recent cache also survives temporary contributor removal.
    class SceneGiGeometryCache {
    public:
        SceneGiGeometryResult Update(std::span<const PreparedDrawPacket>,
                                     const ISceneGeometryResolver &,
                                     std::shared_ptr<const SceneGiGeometry> previous,
                                     SceneGiGeometryStats &);
        void                  Clear();

    private:
        using MeshKey = std::tuple<Uuid, uint64_t, uint64_t, uint64_t, uint32_t>;
        struct Entry {
            std::shared_ptr<const SceneGiMesh> mesh;
            uint64_t                           lastUse = 0;
        };
        std::map<MeshKey, Entry>    meshes;
        std::unique_ptr<ThreadPool> workers;
        uint64_t                    sequence = 0, cachedTriangles = 0;
    };
} // namespace sky::aurora
