//
// Created on 2026/12/02.
//

#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace sky::geometry {
    using Point2   = std::array<double, 2>;
    using Ring     = std::vector<Point2>;
    using Triangle = std::array<uint32_t, 3>;
    struct PlanarLimits {
        double   grid = .001, maxCoordinate = 16384;
        uint32_t maxVertices = 4096;
    };
    double SignedArea(std::span<const Point2> ring);
    bool   ValidateRing(std::span<const Point2> ring, const PlanarLimits &limits, bool convex, std::string &error);
    bool   SnapRing(std::span<const Point2> ring, const PlanarLimits &limits, Ring &output, std::string &error);
    bool   SimplifyRing(std::span<const Point2> ring, const PlanarLimits &limits, Ring &output, std::string &error);
    bool   SegmentsIntersect(
          const Point2 &a, const Point2 &b, const Point2 &c, const Point2 &d, const PlanarLimits &limits, bool &output, std::string &error);
    bool Contains(std::span<const Point2> ring, const Point2 &point, const PlanarLimits &limits, bool &output, std::string &error);
    // Rings are CCW. An empty clipped result is successful; invalid inputs preserve previous output.
    bool ClipHalfPlane(std::span<const Point2> ring, const Point2 &a, const Point2 &b, const PlanarLimits &limits, Ring &output, std::string &error);
    bool InsetConvex(std::span<const Point2> ring, double distance, const PlanarLimits &limits, Ring &output, std::string &error);
    bool InsetConvex(std::span<const Point2> ring, std::span<const double> distances, const PlanarLimits &limits, Ring &output, std::string &error);
    // Clipping may consume short edges. Each output edge retains its original input edge index.
    bool ClipInsetConvex(std::span<const Point2> ring,
                         std::span<const double> distances,
                         const PlanarLimits     &limits,
                         Ring                   &output,
                         std::vector<uint32_t>  &sourceEdges,
                         std::string            &error);
    struct OffsetLoop {
        Ring                  ring;
        std::vector<uint32_t> sourceEdges;
    };
    // Weighted straight-skeleton inward offset supporting simple concave CCW rings and topological splits.
    bool InsetSimple(std::span<const Point2>  ring,
                     std::span<const double>  distances,
                     const PlanarLimits      &limits,
                     std::vector<OffsetLoop> &outputs,
                     std::string             &error);
    struct OrientedBox {
        Point2 center{};
        Point2 axisU{};
        Point2 axisV{};
        double halfU = 0;
        double halfV = 0;
    };
    // Exact minimum-area enclosing oriented box via convex hull rotating calipers; halfU >= halfV.
    bool MinimumAreaOBB(std::span<const Point2> ring, const PlanarLimits &limits, OrientedBox &output, std::string &error);
    // Splits any simple CCW polygon by directed line a->b into left (>= 0) and right (<= 0) CCW loops.
    bool SplitSimplePolygon(std::span<const Point2> ring,
                            const Point2           &a,
                            const Point2           &b,
                            const PlanarLimits     &limits,
                            std::vector<Ring>      &leftLoops,
                            std::vector<Ring>      &rightLoops,
                            std::string            &error);
    bool Triangulate(std::span<const Point2> ring, const PlanarLimits &limits, std::vector<Triangle> &output, std::string &error);
} // namespace sky::geometry
