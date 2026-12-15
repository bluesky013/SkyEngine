//
// Created by blues on 2024/10/14.
//

#pragma once

#include <core/template/ReferenceObject.h>
#include <core/shapes/AABB.h>
#include <vector>

namespace sky {

    struct Triangle;

    struct TriangleMeshView {
        uint32_t numVert;
        uint32_t numTris;

        uint32_t firstVertex;
        uint32_t firstIndex;

        AABB aabb;
    };

    enum class IndexType : uint8_t {
        U16 = 0,
        U32 = 1,
        END = 2
    };

    struct TriangleMesh : public RefObject {
        void AddView(uint32_t firstVtx, uint32_t numVtx, uint32_t firstIdx, uint32_t numIdx, const AABB &box);
        bool TryGetTriangle(uint32_t viewIndex, uint32_t triangleIndex, Triangle &out) const;

        std::vector<uint8_t> indexRaw;
        std::vector<uint8_t> position;
        std::vector<TriangleMeshView> views;

        uint32_t vtxStride = sizeof(Vector3);
        IndexType indexType = IndexType::U32;
    };
} // namespace sky

