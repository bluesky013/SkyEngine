//
// Created by blues on 2024/10/14.
//

#include <core/shapes/TriangleMesh.h>

#include <cmath>
#include <core/shapes/Base.h>
#include <cstring>

namespace sky {

    bool TriangleMesh::TryGetTriangle(uint32_t viewIndex, uint32_t triangleIndex, Triangle &out) const
    {
        if (viewIndex >= views.size() || vtxStride < sizeof(Vector3) || (indexType != IndexType::U16 && indexType != IndexType::U32))
            return false;
        const auto &view = views[viewIndex];
        if (triangleIndex >= view.numTris)
            return false;
        const uint64_t indexSize = indexType == IndexType::U16 ? 2 : 4;
        const uint64_t first     = uint64_t(view.firstIndex) + uint64_t(triangleIndex) * 3;
        if (first > indexRaw.size() / indexSize || 3 > indexRaw.size() / indexSize - first)
            return false;
        Triangle result;
        for (uint32_t corner = 0; corner < 3; ++corner) {
            uint32_t index = 0;
            std::memcpy(&index, indexRaw.data() + (first + corner) * indexSize, indexSize);
            if (index >= view.numVert)
                return false;
            const uint64_t vertex = uint64_t(view.firstVertex) + index;
            if (position.size() < sizeof(Vector3) || vertex > (position.size() - sizeof(Vector3)) / vtxStride)
                return false;
            const uint64_t offset = vertex * vtxStride;
            auto &point = result.v[corner];
            std::memcpy(&point, position.data() + offset, sizeof(point));
            if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z))
                return false;
        }
        out = result;
        return true;
    }

    void TriangleMesh::AddView(uint32_t firstVtx, uint32_t numVtx, uint32_t firstIdx, uint32_t numIdx, const AABB &box)
    {
        views.emplace_back();

        TriangleMeshView &view = views.back();
        view.numVert = numVtx;
        view.numTris = numIdx / 3;

        view.firstVertex = firstVtx;
        view.firstIndex  = firstIdx;

        view.aabb = box;
    }

} // namespace sky
