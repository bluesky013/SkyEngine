//
// Created on 2026/11/28.
//

#include <core/shapes/RayQuery.h>
#include <gtest/gtest.h>
#include <limits>

using namespace sky;

TEST(RayQuery, PreservesMissAndSupportsBackfacesNonUnitDirectionsAndBounds)
{
    const Triangle triangle{{Vector3{0, 0, 2}, Vector3{1, 0, 2}, Vector3{0, 1, 2}}};
    RayTriangleHit hit{99};
    EXPECT_FALSE(IntersectRayTriangle({{2, 2, 0}, {0, 0, 1}}, triangle, 0, 10, hit));
    EXPECT_EQ(hit.distance, 99);
    ASSERT_TRUE(IntersectRayTriangle({{.2f, .3f, 0}, {0, 0, 2}}, triangle, 0, 10, hit));
    EXPECT_FLOAT_EQ(hit.distance, 1);
    EXPECT_FALSE(hit.frontFace);
    EXPECT_NEAR(hit.barycentric.x, .2f, 1e-6f);
    EXPECT_NEAR(hit.barycentric.y, .3f, 1e-6f);
    EXPECT_FALSE(IntersectRayTriangle({{.2f, .3f, 0}, {0, 0, 2}}, triangle, 0, .9f, hit));
    EXPECT_FLOAT_EQ(hit.distance, 1);
    ASSERT_TRUE(IntersectRayTriangle({{.2f, .3f, 3}, {0, 0, -1}}, triangle, 0, 2, hit));
    EXPECT_TRUE(hit.frontFace);
    EXPECT_FALSE(IntersectRayTriangle({{.2f, .3f, 3}, {0, 0, 0}}, triangle, 0, 2, hit));
    EXPECT_FALSE(IntersectRayTriangle({{std::numeric_limits<float>::quiet_NaN(), 0, 0}, {0, 0, 1}}, triangle, 0, 2, hit));
}

TEST(RayQuery, LocalUnitsPreserveWorldRayParameter)
{
    for (const float scale : {1.f, 1.f / 4096, 1.f / 32768, 0x1p-30f, 65536.f, .001f}) {
        SCOPED_TRACE(scale);
        const Triangle triangle{{Vector3{-scale, -scale, 0}, Vector3{scale, -scale, 0}, Vector3{0, scale, 0}}};
        RayTriangleHit hit{99};
        ASSERT_TRUE(IntersectRayTriangle({{0, 0, scale}, {0, 0, -scale}}, triangle, 0, 2, hit));
        EXPECT_FLOAT_EQ(hit.distance, 1);
        EXPECT_TRUE(hit.frontFace);
        EXPECT_FLOAT_EQ(hit.barycentric.x, .25f);
        EXPECT_FLOAT_EQ(hit.barycentric.y, .5f);
        EXPECT_FALSE(IntersectRayTriangle({{0, 0, scale}, {scale, 0, 0}}, triangle, 0, 2, hit));
        EXPECT_FLOAT_EQ(hit.distance, 1);
        auto degenerate = triangle;
        degenerate.v[2] = {0, -scale, 0};
        EXPECT_FALSE(IntersectRayTriangle({{0, 0, scale}, {0, 0, -scale}}, degenerate, 0, 2, hit));
        EXPECT_FLOAT_EQ(hit.distance, 1);
    }
}

TEST(RayQuery, BvhExportPreservesLeafRangesAndUserIdentity)
{
    std::vector<TrianglePrimitive> triangles;
    for (uint32_t i = 0; i < 20; ++i) {
        const float x = float(20 - i);
        triangles.push_back({{{Vector3{x, 0, 0}, Vector3{x + .5f, 0, 0}, Vector3{x, .5f, 0}}}, i});
    }
    Bvh<TrianglePrimitive> tree;
    tree.Build(triangles);
    uint32_t total = 0;
    for (const auto &node : tree.GetNodes()) {
        if (!node.IsLeaf()) {
            EXPECT_LT(node.left, tree.GetNodeCount());
            EXPECT_LT(node.right, tree.GetNodeCount());
            continue;
        }
        ASSERT_LE(uint64_t(node.left) + node.count, tree.GetElements().size());
        for (uint32_t i = 0; i < node.count; ++i) {
            const auto &primitive = tree.GetElements()[node.left + i];
            EXPECT_EQ(primitive.triangle.v[0].x, float(20 - primitive.userData));
        }
        total += node.count;
    }
    EXPECT_EQ(total, 20u);
}
