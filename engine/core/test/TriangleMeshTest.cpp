//
// Created on 2026/11/28.
//

#include <core/shapes/Base.h>
#include <core/shapes/TriangleMesh.h>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;

namespace {
    void FillMesh(TriangleMesh &mesh, IndexType type)
    {
        mesh.indexType = type;
        mesh.vtxStride = 16;
        mesh.position.resize(4 * mesh.vtxStride);
        const Vector3 points[]{{9, 9, 9}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        for (uint32_t i = 0; i < 4; ++i)
            std::memcpy(mesh.position.data() + i * mesh.vtxStride, &points[i], sizeof(Vector3));
        const uint32_t indices[]{99, 2, 0, 1};
        const uint32_t stride = type == IndexType::U16 ? 2 : 4;
        mesh.indexRaw.resize(4 * stride);
        for (uint32_t i = 0; i < 4; ++i)
            std::memcpy(mesh.indexRaw.data() + i * stride, &indices[i], stride);
        mesh.AddView(1, 3, 1, 3, {});
    }
} // namespace

TEST(TriangleMesh, ReadsStridedVerticesAndViewRelativeIndices)
{
    for (const auto type : {IndexType::U16, IndexType::U32}) {
        TriangleMesh mesh;
        FillMesh(mesh, type);
        Triangle result;
        ASSERT_TRUE(mesh.TryGetTriangle(0, 0, result));
        EXPECT_EQ(result.v[0], (Vector3{0, 0, 1}));
        EXPECT_EQ(result.v[1], (Vector3{1, 0, 0}));
        EXPECT_EQ(result.v[2], (Vector3{0, 1, 0}));
    }
}

TEST(TriangleMesh, InvalidReadsPreserveOutput)
{
    for (uint32_t failure = 0; failure < 9; ++failure) {
        TriangleMesh mesh;
        FillMesh(mesh, IndexType::U32);
        if (failure == 0)
            mesh.vtxStride = 0;
        if (failure == 1)
            mesh.views[0].firstIndex = UINT32_MAX;
        if (failure == 2)
            mesh.views[0].firstVertex = UINT32_MAX;
        if (failure == 3)
            mesh.views[0].numVert = 2;
        if (failure == 4)
            mesh.indexRaw.resize(15);
        if (failure == 5)
            mesh.position.resize(55);
        if (failure == 6) {
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(mesh.position.data() + 48, &nan, sizeof(nan));
        }
        Triangle result;
        result.v[0] = result.v[1] = result.v[2] = Vector3{7, 8, 9};
        EXPECT_FALSE(mesh.TryGetTriangle(failure == 7 ? 1 : 0, failure == 8 ? UINT32_MAX : 0, result)) << failure;
        for (const auto &point : result.v)
            EXPECT_EQ(point, (Vector3{7, 8, 9}));
    }
}
