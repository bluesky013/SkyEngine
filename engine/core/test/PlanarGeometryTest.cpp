//
// Created on 2026/12/02.
//

#include <algorithm>
#include <cmath>
#include <core/math/PlanarGeometry.h>
#include <gtest/gtest.h>
#include <limits>
#include <set>

namespace {
    using namespace sky::geometry;
    const Ring square{{0, 0}, {10, 0}, {10, 10}, {0, 10}};
} // namespace
TEST(PlanarGeometry, ConvexInsetAndCollapse)
{
    Ring        result;
    std::string error;
    ASSERT_TRUE(InsetConvex(square, 2, {}, result, error)) << error;
    EXPECT_NEAR(SignedArea(result), 36, 1e-8);
    const auto saved = result;
    EXPECT_FALSE(InsetConvex(square, 6, {}, result, error));
    EXPECT_EQ(result, saved);
    EXPECT_FALSE(InsetConvex({square.data(), square.size()}, std::numeric_limits<double>::infinity(), {}, result, error));
}
TEST(PlanarGeometry, RejectsInvalidTopologyAndBounds)
{
    std::string error;
    EXPECT_FALSE(ValidateRing(Ring{{0, 0}, {10, 10}, {0, 10}, {10, 0}}, {}, false, error));
    EXPECT_FALSE(ValidateRing(Ring{{0, 0}, {10, 0}, {10, 0}, {0, 10}}, {}, false, error));
    EXPECT_FALSE(ValidateRing(Ring{{0, 0}, {10, 0}, {5, 5}, {10, 10}, {0, 10}}, {}, true, error));
    EXPECT_TRUE(ValidateRing(Ring{{0, 0}, {2500, 0}, {0, 2500}}, {}, false, error)) << error;
    EXPECT_FALSE(ValidateRing(Ring{{0, 0}, {20000, 0}, {0, 10}}, {}, false, error));
    PlanarLimits unsafe;
    unsafe.grid = 1e-12;
    EXPECT_FALSE(ValidateRing(square, unsafe, false, error));
}
TEST(PlanarGeometry, ClippedInsetRetainsLineageAfterShortEdgesDisappear)
{
    const Ring            ring{{0, 0}, {1, 0}, {10, 0}, {10, 10}, {0, 10}};
    Ring                  inset;
    std::vector<uint32_t> owners;
    std::string           error;
    ASSERT_TRUE(ClipInsetConvex(ring, std::vector<double>(ring.size(), 2), {}, inset, owners, error)) << error;
    EXPECT_NEAR(SignedArea(inset), 36, 1e-8);
    ASSERT_EQ(owners.size(), inset.size());
    EXPECT_LT(inset.size(), ring.size());
    const auto saved       = inset;
    const auto savedOwners = owners;
    EXPECT_FALSE(ClipInsetConvex(ring, std::vector<double>(ring.size(), 6), {}, inset, owners, error));
    EXPECT_EQ(inset, saved);
    EXPECT_EQ(owners, savedOwners);
    EXPECT_FALSE(ClipInsetConvex(ring, std::vector<double>(2, 2), {}, inset, owners, error));
}
TEST(PlanarGeometry, ClippedInsetTracksDirectEdgeLineageOnGentleCurve)
{
    const Ring            curved{{0, 0}, {5, 0}, {10, 0.25}, {15, 0.75}, {15, 15}, {0, 15}};
    Ring                  inset;
    std::vector<uint32_t> owners;
    std::string           error;
    ASSERT_TRUE(ClipInsetConvex(curved, std::vector<double>(curved.size(), 1.5), {}, inset, owners, error)) << error;
    ASSERT_EQ(inset.size(), owners.size());
    EXPECT_EQ(inset.size(), curved.size());
    for (size_t i = 0; i < owners.size(); ++i)
        EXPECT_LT(owners[i], curved.size());
    std::set<uint32_t> uniqueOwners(owners.begin(), owners.end());
    EXPECT_EQ(uniqueOwners.size(), curved.size());
}
TEST(PlanarGeometry, ClipAndContainment)
{
    Ring        result;
    std::string error;
    ASSERT_TRUE(ClipHalfPlane(square, {4, 10}, {4, 0}, {}, result, error)) << error;
    EXPECT_NEAR(SignedArea(result), 60, 1e-8);
    bool inside = false;
    ASSERT_TRUE(Contains(result, {4, 5}, {}, inside, error));
    EXPECT_TRUE(inside);
    ASSERT_TRUE(Contains(result, {2, 5}, {}, inside, error));
    EXPECT_FALSE(inside);
    ASSERT_TRUE(ClipHalfPlane(square, {11, 10}, {11, 0}, {}, result, error));
    EXPECT_TRUE(result.empty());
}
TEST(PlanarGeometry, TriangulationConservesConcaveArea)
{
    const Ring            ring{{0, 0}, {10, 0}, {10, 4}, {4, 4}, {4, 10}, {0, 10}};
    std::vector<Triangle> result;
    std::string           error;
    ASSERT_TRUE(Triangulate(ring, {}, result, error)) << error;
    double area = 0;
    for (const auto &t : result) {
        const Ring p{ring[t[0]], ring[t[1]], ring[t[2]]};
        EXPECT_GT(SignedArea(p), 0);
        area += SignedArea(p);
    }
    EXPECT_NEAR(area, SignedArea(ring), 1e-8);
}
TEST(PlanarGeometry, CollinearSamplesAndIntersection)
{
    const Ring  ring{{0, 0}, {5, 0}, {10, 0}, {10, 10}, {0, 10}};
    std::string error;
    Ring        inset;
    ASSERT_TRUE(InsetConvex(ring, 2, {}, inset, error)) << error;
    EXPECT_EQ(inset.size(), ring.size());
    std::vector<Triangle> triangles;
    ASSERT_TRUE(Triangulate(ring, {}, triangles, error)) << error;
    bool hit = false;
    ASSERT_TRUE(SegmentsIntersect({0, 0}, {10, 10}, {0, 10}, {10, 0}, {}, hit, error));
    EXPECT_TRUE(hit);
    ASSERT_TRUE(SegmentsIntersect({0, 0}, {10, 0}, {11, 0}, {12, 0}, {}, hit, error));
    EXPECT_FALSE(hit);
}

TEST(PlanarGeometry, SimplificationPreservesBoundaryAndFailureOutput)
{
    Ring        output;
    std::string error;
    const Ring  sampled{{0, 0}, {2, 0}, {5, 0}, {10, 0}, {10, 4}, {10, 10}, {0, 10}, {0, 3}};
    ASSERT_TRUE(SimplifyRing(sampled, {}, output, error)) << error;
    EXPECT_EQ(output, square);
    const auto saved = output;
    EXPECT_FALSE(SimplifyRing(Ring{{0, 0}, {10, 10}, {0, 10}, {10, 0}}, {}, output, error));
    EXPECT_EQ(output, saved);
}
TEST(PlanarGeometry, SignedAreaRemainsAccurateAtLargeWorldOffset)
{
    const Ring shifted{{2000.0, 2000.0}, {2000.1, 2000.0}, {2000.1, 2000.1}, {2000.0, 2000.1}};
    EXPECT_NEAR(SignedArea(shifted), 0.01, 1e-12);
}
TEST(PlanarGeometry, TriangulationHandlesConcaveRingWithCollinearEdgeVertices)
{
    const Ring            ring{{0, 0}, {5, 0}, {10, 0}, {10, 4}, {7, 4}, {4, 4}, {4, 7}, {4, 10}, {0, 10}, {0, 5}};
    std::vector<Triangle> triangles;
    std::string           error;
    ASSERT_TRUE(Triangulate(ring, {}, triangles, error)) << error;
    double area = 0;
    for (const auto &t : triangles) {
        const Ring tri{ring[t[0]], ring[t[1]], ring[t[2]]};
        const auto a = SignedArea(tri);
        EXPECT_GT(a, 0);
        area += a;
    }
    EXPECT_NEAR(area, SignedArea(ring), 1e-8);
}
TEST(PlanarGeometry, InsetSimpleHandlesLShapeAndWeightedEdges)
{
    const Ring              lShape{{0, 0}, {20, 0}, {20, 8}, {8, 8}, {8, 20}, {0, 20}};
    std::vector<OffsetLoop> outputs;
    std::string             error;
    ASSERT_TRUE(InsetSimple(lShape, std::vector<double>(lShape.size(), 2.0), {}, outputs, error)) << error;
    ASSERT_EQ(outputs.size(), 1u);
    EXPECT_EQ(outputs[0].ring.size(), 6u);
    EXPECT_NEAR(SignedArea(outputs[0].ring), 112.0, 1e-6);
    ASSERT_EQ(outputs[0].sourceEdges.size(), 6u);
    for (uint32_t i = 0; i < 6; ++i)
        EXPECT_EQ(outputs[0].sourceEdges[i], i);

    const std::vector<double> weighted{3.0, 1.0, 1.0, 1.0, 1.0, 1.0};
    ASSERT_TRUE(InsetSimple(lShape, weighted, {}, outputs, error)) << error;
    ASSERT_EQ(outputs.size(), 1u);
    // Bottom arm height shrinks from 8 to 4 (z: 3..7), x: 1..19 (72); upper wing x: 1..7, z: 7..19 (72) -> total 144.
    EXPECT_NEAR(SignedArea(outputs[0].ring), 144.0, 1e-6);
}
TEST(PlanarGeometry, InsetSimpleSplitsBarbellAndCollapsesThinArms)
{
    // Barbell: two 12x12 lobes linked by a 4 m tall neck that splits apart at inset 2.5 m.
    const Ring barbell{{0, 0}, {12, 0}, {12, 4}, {20, 4}, {20, 0}, {32, 0}, {32, 12}, {20, 12}, {20, 8}, {12, 8}, {12, 12}, {0, 12}};
    std::vector<OffsetLoop> outputs;
    std::string             error;
    ASSERT_TRUE(InsetSimple(barbell, std::vector<double>(barbell.size(), 2.5), {}, outputs, error)) << error;
    ASSERT_EQ(outputs.size(), 2u);
    double totalArea = 0;
    for (const auto &loop : outputs) {
        EXPECT_NEAR(SignedArea(loop.ring), 49.0, 1e-4);
        totalArea += SignedArea(loop.ring);
    }
    EXPECT_NEAR(totalArea, 98.0, 1e-4);

    // U-shape with two 6 m arms and an 8 m base: inset 3.5 m collapses both arms and retains the 23x1 base.
    const Ring uShape{{0, 0}, {30, 0}, {30, 20}, {24, 20}, {24, 8}, {6, 8}, {6, 20}, {0, 20}};
    ASSERT_TRUE(InsetSimple(uShape, std::vector<double>(uShape.size(), 3.5), {}, outputs, error)) << error;
    ASSERT_EQ(outputs.size(), 1u);
    EXPECT_NEAR(SignedArea(outputs[0].ring), 23.0, 1e-4);

    const auto saved = outputs;
    EXPECT_FALSE(InsetSimple(uShape, std::vector<double>(uShape.size(), 5.0), {}, outputs, error));
    EXPECT_EQ(outputs.size(), saved.size());
}
TEST(PlanarGeometry, MinimumAreaOBBMatchesRotatedRectangleAndLShape)
{
    const double c = std::cos(0.6457718232379019), s = std::sin(0.6457718232379019);
    const auto   rot = [&](double x, double y) -> Point2 { return {x * c - y * s + 15.0, x * s + y * c - 7.0}; };
    Ring         rect{rot(-6, -2.5), rot(6, -2.5), rot(6, 2.5), rot(-6, 2.5)};
    OrientedBox  obb{}, rotatedObb{};
    std::string  error;
    ASSERT_TRUE(MinimumAreaOBB(rect, {}, obb, error)) << error;
    EXPECT_NEAR(obb.halfU, 6.0, 2e-3);
    EXPECT_NEAR(obb.halfV, 2.5, 2e-3);
    EXPECT_NEAR(obb.center[0], 15.0, 2e-3);
    EXPECT_NEAR(obb.center[1], -7.0, 2e-3);
    std::rotate(rect.begin(), rect.begin() + 2, rect.end());
    ASSERT_TRUE(MinimumAreaOBB(rect, {}, rotatedObb, error)) << error;
    EXPECT_NEAR(obb.axisU[0], rotatedObb.axisU[0], 1e-9);
    EXPECT_NEAR(obb.axisU[1], rotatedObb.axisU[1], 1e-9);

    const Ring lShape{{0, 0}, {20, 0}, {20, 8}, {8, 8}, {8, 20}, {0, 20}};
    ASSERT_TRUE(MinimumAreaOBB(lShape, {}, obb, error)) << error;
    EXPECT_LE(4.0 * obb.halfU * obb.halfV, 400.0 + 1e-4);
    for (const auto &p : lShape) {
        const double du = std::abs((p[0] - obb.center[0]) * obb.axisU[0] + (p[1] - obb.center[1]) * obb.axisU[1]);
        const double dv = std::abs((p[0] - obb.center[0]) * obb.axisV[0] + (p[1] - obb.center[1]) * obb.axisV[1]);
        EXPECT_LE(du, obb.halfU + 1e-3);
        EXPECT_LE(dv, obb.halfV + 1e-3);
    }
}
TEST(PlanarGeometry, SplitSimplePolygonHandlesCollinearReflexEdgeAndMultiLoopSplit)
{
    const Ring        lShape{{0, 0}, {20, 0}, {20, 8}, {8, 8}, {8, 20}, {0, 20}};
    std::vector<Ring> leftLoops, rightLoops;
    std::string       error;
    // Split directly along the collinear reflex edge z = 8.
    ASSERT_TRUE(SplitSimplePolygon(lShape, {0, 8}, {20, 8}, {}, leftLoops, rightLoops, error)) << error;
    ASSERT_EQ(leftLoops.size(), 1u);
    ASSERT_EQ(rightLoops.size(), 1u);
    EXPECT_NEAR(SignedArea(leftLoops[0]), 96.0, 1e-4);
    EXPECT_NEAR(SignedArea(rightLoops[0]), 160.0, 1e-4);

    // Split U-shape across both arms: 2 disjoint top loops (6x8 each) + 1 bottom U-loop (area 336).
    const Ring uShape{{0, 0}, {30, 0}, {30, 20}, {24, 20}, {24, 8}, {6, 8}, {6, 20}, {0, 20}};
    ASSERT_TRUE(SplitSimplePolygon(uShape, {0, 12}, {30, 12}, {}, leftLoops, rightLoops, error)) << error;
    ASSERT_EQ(leftLoops.size(), 2u);
    ASSERT_EQ(rightLoops.size(), 1u);
    EXPECT_NEAR(SignedArea(leftLoops[0]) + SignedArea(leftLoops[1]), 96.0, 1e-4);
    EXPECT_NEAR(SignedArea(rightLoops[0]), 288.0, 1e-4);
    EXPECT_NEAR(SignedArea(leftLoops[0]) + SignedArea(leftLoops[1]) + SignedArea(rightLoops[0]), SignedArea(uShape), 1e-4);

    const auto savedLeft = leftLoops;
    EXPECT_FALSE(SplitSimplePolygon(uShape, {5, 5}, {5, 5}, {}, leftLoops, rightLoops, error));
    EXPECT_EQ(leftLoops.size(), savedLeft.size());
}
