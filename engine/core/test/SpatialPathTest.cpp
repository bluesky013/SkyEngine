//
// Created on 2026/12/02.
//

#include <cmath>
#include <core/math/SpatialPath.h>
#include <gtest/gtest.h>
#include <limits>

namespace {
    using namespace sky::path;
    Segment Line(Point a, Point b)
    {
        return {SegmentKind::LINEAR, {a, a, b, b}};
    }
} // namespace
TEST(SpatialPath, LinearDistanceAndFailurePreserveOutput)
{
    PathSampler sampler;
    std::string error;
    ASSERT_TRUE(sampler.Build({{Line({0, 0, 0}, {3, 4, 0})}, false}, {}, error)) << error;
    EXPECT_NEAR(sampler.Length(), 5, 1e-10);
    PathSample output;
    ASSERT_TRUE(sampler.Sample(2.5, output, error));
    EXPECT_NEAR(output.position[0], 1.5, 1e-10);
    EXPECT_NEAR(output.position[1], 2, 1e-10);
    EXPECT_FALSE(sampler.Sample(-1, output, error));
    EXPECT_NEAR(output.position[0], 1.5, 1e-10);
    EXPECT_FALSE(sampler.Build({{Line({0, 0, 0}, {0, 0, 0})}, false}, {}, error));
    EXPECT_NEAR(sampler.Length(), 5, 1e-10);
}
TEST(SpatialPath, BezierNonuniformSpeedUsesDistance)
{
    SpatialPath path{{{SegmentKind::BEZIER, {{{0, 0, 0}, {.1, 0, 0}, {.2, 0, 0}, {10, 0, 0}}}}}, false};
    PathSampler sampler;
    std::string error;
    ASSERT_TRUE(sampler.Build(path, {}, error)) << error;
    PathSample output;
    ASSERT_TRUE(sampler.Sample(5, output, error));
    EXPECT_NEAR(output.position[0], 5, 1e-8);
}
TEST(SpatialPath, CurvedLengthMatchesIndependentDenseReference)
{
    const Segment s{SegmentKind::BEZIER, {{{0, 0, 0}, {0, 0, 20}, {20, 0, 20}, {20, 0, 0}}}};
    PathSampler   sampler;
    std::string   error;
    ASSERT_TRUE(sampler.Build({{s}, false}, {}, error)) << error;
    double     reference = 0;
    PathSample previous, current;
    ASSERT_TRUE(Evaluate(s, 0, previous, error));
    for (uint32_t i = 1; i <= 20000; ++i) {
        ASSERT_TRUE(Evaluate(s, double(i) / 20000, current, error));
        reference += std::hypot(current.position[0] - previous.position[0], current.position[2] - previous.position[2]);
        previous = current;
    }
    EXPECT_NEAR(sampler.Length(), reference, .001);
    double distance = -1;
    for (const auto &k : sampler.Knots()) {
        EXPECT_GT(k.distance, distance);
        distance = k.distance;
    }
    ASSERT_TRUE(sampler.Sample(sampler.Length() * .5, current, error));
    EXPECT_NEAR(current.position[0], 10, .001);
    EXPECT_NEAR(current.position[2], 15, .001);
}
TEST(SpatialPath, RejectsInvalidAndCuspInputs)
{
    PathSampler     sampler;
    std::string     error;
    SamplingOptions options;
    EXPECT_FALSE(sampler.Build({{Line({0, 0, 0}, {1, 0, 0}), Line({2, 0, 0}, {3, 0, 0})}, false}, options, error));
    EXPECT_FALSE(sampler.Build({{Line({0, 0, 0}, {1, 0, 0})}, true}, options, error));
    EXPECT_FALSE(sampler.Build({{{SegmentKind::END, {}}}, false}, options, error));
    EXPECT_FALSE(sampler.Build({{Line({0, 0, 0}, {std::numeric_limits<double>::infinity(), 0, 0})}, false}, options, error));
    EXPECT_FALSE(sampler.Build({{{SegmentKind::BEZIER, {{{0, 0, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 0}}}}}, false}, options, error));
    options.maxSamples = 2;
    EXPECT_FALSE(sampler.Build({{Line({0, 0, 0}, {10, 0, 0})}, false}, options, error));
}
TEST(SpatialPath, MultiSegmentBoundaryAndClosedPath)
{
    SpatialPath path{{Line({0, 0, 0}, {10, 0, 0}), Line({10, 0, 0}, {10, 0, 10}), Line({10, 0, 10}, {0, 0, 10}), Line({0, 0, 10}, {0, 0, 0})}, true};
    PathSampler sampler;
    std::string error;
    ASSERT_TRUE(sampler.Build(path, {}, error));
    PathSample sample;
    ASSERT_TRUE(sampler.Sample(15, sample, error));
    EXPECT_NEAR(sample.position[0], 10, 1e-9);
    EXPECT_NEAR(sample.position[2], 5, 1e-9);
    ASSERT_TRUE(sampler.Sample(40, sample, error));
    EXPECT_NEAR(sample.position[2], 0, 1e-9);
}
TEST(SpatialPath, CurvatureMatchesAnalyticLineAndCircularArc)
{
    std::string error;
    double      kappa = -1;
    const auto  line  = Line({0, 0, 0}, {20, 0, 0});
    ASSERT_TRUE(Curvature(line, .5, kappa, error)) << error;
    EXPECT_DOUBLE_EQ(kappa, 0.0);
    PathSampler sampler;
    ASSERT_TRUE(sampler.Build({{line}, false}, {}, error)) << error;
    EXPECT_DOUBLE_EQ(sampler.MaxCurvature(), 0.0);

    constexpr double r = 20.0;
    const double     c = 4.0 * (std::sqrt(2.0) - 1.0) / 3.0;
    const double     k = r * c;
    const Segment    arc{SegmentKind::BEZIER, {{{r, 0, 0}, {r, 0, k}, {k, 0, r}, {0, 0, r}}}};
    ASSERT_TRUE(Curvature(arc, 0.0, kappa, error)) << error;
    EXPECT_NEAR(kappa, 2.0 * (1.0 - c) / (3.0 * c * c * r), 1e-10);
    ASSERT_TRUE(Curvature(arc, 0.5, kappa, error)) << error;
    EXPECT_NEAR(kappa, 1.0 / r, 5e-4);
    ASSERT_TRUE(sampler.Build({{arc}, false}, {}, error)) << error;
    EXPECT_NEAR(sampler.MaxCurvature(), 1.0 / r, 1e-3);

    const Segment nonuniform{SegmentKind::BEZIER, {{{0, 0, 0}, {.05, 0, 0}, {.1, 0, 0}, {10, 0, 0}}}};
    ASSERT_TRUE(sampler.Build({{nonuniform}, false}, {}, error)) << error;
    PathSample sample;
    for (const double d : {0.5, 2.5, 5.0, 8.75}) {
        ASSERT_TRUE(sampler.Sample(d, sample, error)) << error;
        EXPECT_NEAR(sample.position[0], d, 1e-10);
    }
}
TEST(SpatialPath, SampleFrameProducesOrthonormalRotationMinimizingFrames)
{
    const auto dot3   = [](Point a, Point b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    const auto cross3 = [](Point a, Point b) -> Point {
        return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    const auto checkFrame = [&](const PathFrame &f) {
        EXPECT_NEAR(dot3(f.tangent, f.tangent), 1.0, 1e-10);
        EXPECT_NEAR(dot3(f.normal, f.normal), 1.0, 1e-10);
        EXPECT_NEAR(dot3(f.binormal, f.binormal), 1.0, 1e-10);
        EXPECT_NEAR(dot3(f.tangent, f.normal), 0.0, 1e-10);
        EXPECT_NEAR(dot3(f.tangent, f.binormal), 0.0, 1e-10);
        EXPECT_NEAR(dot3(f.normal, f.binormal), 0.0, 1e-10);
        EXPECT_NEAR(dot3(cross3(f.tangent, f.normal), f.binormal), 1.0, 1e-10);
    };
    // 3D climbing S-curve with inflection point where Frenet-Serret would flip 180 deg.
    const Segment sCurve3D{SegmentKind::BEZIER, {{{0, 0, 0}, {10, 2, -6}, {20, 4, 6}, {30, 6, 0}}}};
    PathSampler   sampler;
    std::string   error;
    ASSERT_TRUE(sampler.Build({{sCurve3D}, false}, {}, error)) << error;
    PathFrame prev{}, cur{};
    ASSERT_TRUE(sampler.SampleFrame(0.0, prev, error)) << error;
    checkFrame(prev);
    for (int i = 1; i <= 40; ++i) {
        ASSERT_TRUE(sampler.SampleFrame(sampler.Length() * i / 40.0, cur, error)) << error;
        checkFrame(cur);
        EXPECT_GT(dot3(prev.normal, cur.normal), 0.98);
        prev = cur;
    }

    // Smooth closed 3D loop must close its normal continuously without a seam jump.
    constexpr double r = 10.0;
    const double     k = r * (4.0 * (std::sqrt(2.0) - 1.0) / 3.0);
    SpatialPath      closed3D{{{SegmentKind::BEZIER, {{{r, 0, 0}, {r, 1, k}, {k, 2, r}, {0, 2, r}}}},
                               {SegmentKind::BEZIER, {{{0, 2, r}, {-k, 2, r}, {-r, 1, k}, {-r, 0, 0}}}},
                               {SegmentKind::BEZIER, {{{-r, 0, 0}, {-r, -1, -k}, {-k, -2, -r}, {0, -2, -r}}}},
                               {SegmentKind::BEZIER, {{{0, -2, -r}, {k, -2, -r}, {r, -1, -k}, {r, 0, 0}}}}},
                              true};
    ASSERT_TRUE(sampler.Build(closed3D, {}, error)) << error;
    PathFrame fStart{}, fEnd{};
    ASSERT_TRUE(sampler.SampleFrame(0.0, fStart, error)) << error;
    ASSERT_TRUE(sampler.SampleFrame(sampler.Length(), fEnd, error)) << error;
    checkFrame(fStart);
    checkFrame(fEnd);
    EXPECT_GT(dot3(fStart.normal, fEnd.normal), 0.9999);
}
