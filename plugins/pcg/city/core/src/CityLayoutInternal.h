//
// Created on 2026/12/13.
//

#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>
#include <pcg/city/CityLayout.h>
#include <vector>

namespace sky::pcg::city::v2::detail {
    inline constexpr geometry::PlanarLimits kPlanarLimits{.001, 16384, 4096};

    inline Point2 Add(Point2 a, Point2 b)
    {
        return {a[0] + b[0], a[1] + b[1]};
    }
    inline Point2 Sub(Point2 a, Point2 b)
    {
        return {a[0] - b[0], a[1] - b[1]};
    }
    inline Point2 Mul(Point2 a, double v)
    {
        return {a[0] * v, a[1] * v};
    }
    inline double Dot(Point2 a, Point2 b)
    {
        return a[0] * b[0] + a[1] * b[1];
    }
    inline double Length(Point2 a)
    {
        return std::hypot(a[0], a[1]);
    }
    inline Point2 Left(Point2 a)
    {
        return {-a[1], a[0]};
    }
    inline Point2 Lerp(Point2 a, Point2 b, double t)
    {
        return Add(a, Mul(Sub(b, a), t));
    }
    inline Point2 SnapPt(Point2 p)
    {
        return {std::llround(p[0] / kPlanarLimits.grid) * kPlanarLimits.grid,
                std::llround(p[1] / kPlanarLimits.grid) * kPlanarLimits.grid};
    }
    inline int64_t IntCross(Point2 a, Point2 b, Point2 c)
    {
        const int64_t ax = std::llround(a[0] / kPlanarLimits.grid), ay = std::llround(a[1] / kPlanarLimits.grid);
        const int64_t bx = std::llround(b[0] / kPlanarLimits.grid), by = std::llround(b[1] / kPlanarLimits.grid);
        const int64_t cx = std::llround(c[0] / kPlanarLimits.grid), cy = std::llround(c[1] / kPlanarLimits.grid);
        return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    }
    inline double Cross2(Point2 a, Point2 b, Point2 c)
    {
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    }
    inline double SectorAngle(Point2 u, Point2 v)
    {
        double angle = std::atan2(u[0] * v[1] - u[1] * v[0], Dot(u, v));
        if (angle <= 0)
            angle += 2.0 * std::numbers::pi;
        return angle;
    }
    inline bool Fail(Diagnostic &error, std::string stage, std::string code, std::string id, std::string field, std::string message)
    {
        error = {std::move(stage), std::move(code), std::move(id), std::move(field), std::move(message)};
        return false;
    }
    inline bool Identifier(const std::string &id)
    {
        return !id.empty() && id.size() <= 96 && std::all_of(id.begin(), id.end(), [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        });
    }
    struct Box2 {
        double minX = 0, maxX = 0, minY = 0, maxY = 0;
    };
    inline Box2 MakeBox(const Ring &ring, double pad = 0)
    {
        Box2 box{ring[0][0], ring[0][0], ring[0][1], ring[0][1]};
        for (const auto &p : ring) {
            box.minX = std::min(box.minX, p[0]);
            box.maxX = std::max(box.maxX, p[0]);
            box.minY = std::min(box.minY, p[1]);
            box.maxY = std::max(box.maxY, p[1]);
        }
        box.minX -= pad;
        box.maxX += pad;
        box.minY -= pad;
        box.maxY += pad;
        return box;
    }
    inline bool BoxesOverlap(const Box2 &a, const Box2 &b)
    {
        return !(a.maxX < b.minX || b.maxX < a.minX || a.maxY < b.minY || b.maxY < a.minY);
    }
    inline void PushSnappedUnique(Ring &ring, Point2 p)
    {
        const auto q = SnapPt(p);
        if (ring.empty() || ring.back() != q)
            ring.push_back(q);
    }
    inline void PushSnappedUniqueElev(Ring &ring, std::vector<double> &elevs, Point2 p, double y)
    {
        const auto q = SnapPt(p);
        if (ring.empty() || ring.back() != q) {
            ring.push_back(q);
            elevs.push_back(y);
        }
    }

    bool SolveLotFootprint(Lot &lot, double setback, Diagnostic &error);
    bool SubdivideCityBlock(CityBlock                       &block,
                            const std::vector<const Road *> &curbRoads,
                            const std::vector<double>       &curbElev,
                            const PlanningProfile           &profile,
                            std::vector<Lot>                &lots,
                            Diagnostic                      &error);
} // namespace sky::pcg::city::v2::detail
