//
// Created on 2026/12/13.
//

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <core/math/PlanarGeometry.h>

namespace sky::geometry::detail {
    using IntPoint = std::array<int64_t, 2>;

    inline bool Fail(std::string &error, const char *why)
    {
        error = why;
        return false;
    }
    inline double Cross(const Point2 &a, const Point2 &b, const Point2 &c)
    {
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    }
    inline int64_t Cross(const IntPoint &a, const IntPoint &b, const IntPoint &c)
    {
        return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    }
    inline bool Limits(const PlanarLimits &l, std::string &error)
    {
        return (std::isfinite(l.grid) && l.grid > 0 && std::isfinite(l.maxCoordinate) && l.maxCoordinate > 0 && l.maxCoordinate / l.grid <= 1e8 &&
                l.maxVertices >= 3 && l.maxVertices <= 4096) ||
               Fail(error, "polygon: invalid numeric limits");
    }
    inline bool Convert(const Point2 &p, const PlanarLimits &l, IntPoint &v, std::string &error)
    {
        for (size_t i = 0; i < 2; ++i) {
            if (!std::isfinite(p[i]) || std::abs(p[i]) > l.maxCoordinate)
                return Fail(error, "polygon: coordinate outside range");
            v[i] = std::llround(p[i] / l.grid);
        }
        return true;
    }
    inline bool On(const IntPoint &a, const IntPoint &b, const IntPoint &p)
    {
        return Cross(a, b, p) == 0 && p[0] >= std::min(a[0], b[0]) && p[0] <= std::max(a[0], b[0]) && p[1] >= std::min(a[1], b[1]) &&
               p[1] <= std::max(a[1], b[1]);
    }
    inline bool Intersects(const IntPoint &a, const IntPoint &b, const IntPoint &c, const IntPoint &d)
    {
        const auto x = Cross(a, b, c), y = Cross(a, b, d), z = Cross(c, d, a), w = Cross(c, d, b);
        return On(a, b, c) || On(a, b, d) || On(c, d, a) || On(c, d, b) ||
               (((x < 0 && y > 0) || (x > 0 && y < 0)) && ((z < 0 && w > 0) || (z > 0 && w < 0)));
    }
    // Strip sub-grid reversing spikes produced when snapping a nearly pinched vertex.
    inline bool StripReversingSpikes(Ring &clean, std::vector<uint32_t> *lineage, const PlanarLimits &l, std::string &error)
    {
        bool stripped = true;
        while (stripped && clean.size() >= 3) {
            stripped       = false;
            const size_t n = clean.size();
            for (size_t i = 0; i < n; ++i) {
                const size_t prev = (i + n - 1) % n, next = (i + 1) % n;
                IntPoint     a{}, b{}, c{};
                if (!Convert(clean[prev], l, a, error) || !Convert(clean[i], l, b, error) || !Convert(clean[next], l, c, error))
                    return false;
                if (Cross(a, b, c) == 0 && (b[0] - a[0]) * (c[0] - b[0]) + (b[1] - a[1]) * (c[1] - b[1]) < 0) {
                    clean.erase(clean.begin() + static_cast<ptrdiff_t>(i));
                    if (lineage)
                        lineage->erase(lineage->begin() + static_cast<ptrdiff_t>(i));
                    stripped = true;
                    break;
                }
            }
        }
        return true;
    }
} // namespace sky::geometry::detail
