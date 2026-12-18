//
// Offline HLOD cluster builder: groups scene meshes into spatial clusters,
// merges geometry in cluster-local space, bakes per-item albedo into vertex
// colors (or groups by material), simplifies via meshoptimizer, and emits
// ready-to-save v7 MeshAssetData proxies.
//

#pragma once

#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/cook/mesh/MeshProcess.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/shapes/AABB.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky::aurora::cook {

    struct HlodSourceMesh {
        std::vector<Vector3>  positions;
        std::vector<Vector3>  normals;
        std::vector<Vector2>  uvs;
        std::vector<uint32_t> indices;
        Matrix4               worldTransform = Matrix4::Identity();
        Vector4               baseColor{0.7f, 0.7f, 0.7f, 1.f};
        Uuid                  material;
    };

    struct HlodBuildConfig {
        float    clusterSize         = 512.f;
        float    targetRatio         = 0.12f;
        uint32_t maxClusterTriangles = 4096;
        float    targetError         = 0.08f;
        bool     allowSloppyFallback = true;
        bool     mergeMaterials      = true;
        Uuid     proxyMaterial;
        uint32_t lodLevels           = 1;
    };

    struct HlodClusterProxy {
        int32_t       gridX               = 0;
        int32_t       gridZ               = 0;
        Vector3       worldOrigin;
        AABB          worldBounds;
        uint32_t      sourceItemCount     = 0;
        uint32_t      sourceTriangleCount = 0;
        uint32_t      proxyTriangleCount  = 0;
        CookedMesh    cooked;
        MeshAssetData asset;
    };

    MeshCookStatus ExtractHlodSourceFromCooked(const CookedMesh &mesh,
                                               const Matrix4    &worldTransform,
                                               const Vector4    &baseColor,
                                               const Uuid       &material,
                                               HlodSourceMesh   &out);

    MeshCookStatus BuildHlodClusters(std::span<const HlodSourceMesh> items,
                                     const HlodBuildConfig          &config,
                                     std::vector<HlodClusterProxy>  &out);

} // namespace sky::aurora::cook
