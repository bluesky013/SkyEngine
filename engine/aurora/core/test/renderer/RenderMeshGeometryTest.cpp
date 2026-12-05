//
// Created on 2026/11/28.
//

#include <aurora/renderer/RenderMeshGeometry.h>
#include <aurora/renderer/RenderResourceTypes.h>
#include <core/shapes/Base.h>
#include <core/shapes/TriangleMesh.h>
#include <cstring>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;
using namespace sky::aurora;

namespace {
    RenderResourcePayload GeometryPayload(sky::aurora::IndexType type)
    {
        RenderResourcePayload payload;
        auto                 &mesh = payload.mesh.emplace();
        mesh.streams.push_back({8, 64, 16});
        mesh.attributes.push_back({.binding = 0, .offset = 4, .format = Format::F_RGB32, .semantic = "POSITION"});
        mesh.lods.push_back({.offset = 72, .size = type == sky::aurora::IndexType::U16 ? 12u : 24u, .type = type});
        auto &lod = mesh.lods.front();
        lod.sections.push_back({.indexCount = 3, .instanceCount = 1, .firstIndex = 3, .vertexOffset = -1});
        payload.bytes.resize(96);
        const Vector3 points[]{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
        for (size_t i = 0; i < 4; ++i)
            std::memcpy(payload.bytes.data() + 12 + i * 16, &points[i], sizeof(Vector3));
        const uint32_t indices[]{1, 2, 3, 2, 3, 4};
        const size_t   stride = type == sky::aurora::IndexType::U16 ? 2 : 4;
        for (size_t i = 0; i < 6; ++i)
            std::memcpy(payload.bytes.data() + 72 + i * stride, &indices[i], stride);
        return payload;
    }
} // namespace

TEST(RenderMeshGeometry, OwnsStridedSubmeshPositionsAndSignedBaseVertices)
{
    for (const auto type : {sky::aurora::IndexType::U16, sky::aurora::IndexType::U32}) {
        auto       payload = GeometryPayload(type);
        const auto decoded = DecodeRenderMeshGeometry(payload);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<const TriangleMesh>>(decoded));
        const auto geometry = std::get<std::shared_ptr<const TriangleMesh>>(decoded);
        ASSERT_EQ(geometry->views.size(), 1u);
        Triangle triangle;
        ASSERT_TRUE(geometry->TryGetTriangle(0, 0, triangle));
        EXPECT_EQ(triangle.v[0], (Vector3{1, 0, 0}));
        EXPECT_EQ(triangle.v[2], (Vector3{0, 0, 1}));
        std::fill(payload.bytes.begin(), payload.bytes.end(), 0);
        ASSERT_TRUE(geometry->TryGetTriangle(0, 0, triangle));
        EXPECT_EQ(triangle.v[0], (Vector3{1, 0, 0}));
    }
}

TEST(RenderMeshGeometry, RejectsMalformedRangesBudgetAndNonfinitePositions)
{
    for (uint32_t failure = 0; failure < 7; ++failure) {
        auto  payload = GeometryPayload(sky::aurora::IndexType::U32);
        auto &mesh    = *payload.mesh;
        if (failure == 0)
            mesh.lods[0].sections[0].vertexOffset = -10;
        if (failure == 1)
            mesh.lods[0].sections[0].firstIndex = UINT32_MAX;
        if (failure == 2)
            mesh.streams[0].stride = 0;
        if (failure == 3)
            mesh.streams[0].offset = UINT64_MAX;
        if (failure == 4)
            mesh.lods[0].sections[0].indexCount = 2;
        if (failure == 5) {
            const float nan = std::numeric_limits<float>::quiet_NaN();
            std::memcpy(payload.bytes.data() + 28, &nan, sizeof(nan));
        }
        EXPECT_TRUE(std::holds_alternative<RendererError>(DecodeRenderMeshGeometry(payload, failure == 6 ? 0 : 4))) << failure;
    }
}
