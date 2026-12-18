//
// Created on 2026/12/02.
//

#include <core/math/PlanarGeometry.h>

#include "PlanarGeometryInternal.h"
#include <numeric>

namespace sky::geometry {
    using namespace detail;

    double SignedArea(std::span<const Point2> ring)
    {
        if (ring.size() < 3)
            return 0;
        // Shift to ring[0] so small polygons at large world offsets avoid catastrophic cancellation.
        const auto &origin = ring[0];
        double      area   = 0;
        for (size_t i = 1; i + 1 < ring.size(); ++i) {
            const auto &a = ring[i], &b = ring[i + 1];
            area += (a[0] - origin[0]) * (b[1] - origin[1]) - (a[1] - origin[1]) * (b[0] - origin[0]);
        }
        return area * .5;
    }
    bool ValidateRing(std::span<const Point2> ring, const PlanarLimits &l, bool convex, std::string &error)
    {
        if (!Limits(l, error))
            return false;
        if (ring.size() < 3 || ring.size() > l.maxVertices)
            return Fail(error, "polygon: invalid vertex count");
        std::vector<IntPoint> p(ring.size());
        for (size_t i = 0; i < ring.size(); ++i)
            if (!Convert(ring[i], l, p[i], error))
                return false;
        struct EdgeBox {
            int64_t minX, maxX, minY, maxY;
        };
        std::vector<EdgeBox> boxes(p.size());
        for (size_t i = 0; i < p.size(); ++i) {
            const auto next = (i + 1) % p.size();
            boxes[i] = {std::min(p[i][0], p[next][0]), std::max(p[i][0], p[next][0]), std::min(p[i][1], p[next][1]), std::max(p[i][1], p[next][1])};
        }
        double area = 0;
        for (size_t i = 0; i < p.size(); ++i) {
            const auto next = (i + 1) % p.size(), after = (i + 2) % p.size();
            if (p[i] == p[next])
                return Fail(error, "polygon: collapsed edge");
            const auto cross = Cross(p[i], p[next], p[after]);
            if (convex && cross < 0)
                return Fail(error, "polygon: unsupported concavity");
            if (cross == 0 && (p[next][0] - p[i][0]) * (p[after][0] - p[next][0]) + (p[next][1] - p[i][1]) * (p[after][1] - p[next][1]) < 0)
                return Fail(error, "polygon: reversing edge");
            area += static_cast<double>(p[i][0] - p[0][0]) * static_cast<double>(p[next][1] - p[0][1]) -
                    static_cast<double>(p[i][1] - p[0][1]) * static_cast<double>(p[next][0] - p[0][0]);
            const auto &bi = boxes[i];
            for (size_t j = i + 1; j < p.size(); ++j) {
                const auto jnext = (j + 1) % p.size();
                if (j == next || jnext == i)
                    continue;
                const auto &bj = boxes[j];
                if (bi.maxX < bj.minX || bj.maxX < bi.minX || bi.maxY < bj.minY || bj.maxY < bi.minY)
                    continue;
                if (Intersects(p[i], p[next], p[j], p[jnext]))
                    return Fail(error, "polygon: self intersection");
            }
        }
        return area > 0 || Fail(error, "polygon: expected positive CCW area");
    }
    bool SnapRing(std::span<const Point2> ring, const PlanarLimits &l, Ring &out, std::string &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        Ring result;
        result.reserve(ring.size());
        for (const auto &p : ring) {
            IntPoint q{};
            if (!Convert(p, l, q, error))
                return false;
            result.push_back({q[0] * l.grid, q[1] * l.grid});
        }
        if (!ValidateRing(result, l, false, error))
            return false;
        out = std::move(result);
        return true;
    }
    bool SimplifyRing(std::span<const Point2> ring, const PlanarLimits &l, Ring &out, std::string &error)
    {
        Ring result;
        if (!SnapRing(ring, l, result, error))
            return false;
        bool changed = true;
        while (changed && result.size() > 3) {
            changed = false;
            for (size_t i = 0; i < result.size(); ++i) {
                IntPoint a{}, b{}, c{};
                if (!Convert(result[(i + result.size() - 1) % result.size()], l, a, error) || !Convert(result[i], l, b, error) ||
                    !Convert(result[(i + 1) % result.size()], l, c, error))
                    return false;
                if (Cross(a, b, c) == 0) {
                    result.erase(result.begin() + static_cast<ptrdiff_t>(i));
                    changed = true;
                    break;
                }
            }
        }
        if (!ValidateRing(result, l, false, error))
            return false;
        out = std::move(result);
        return true;
    }
    bool SegmentsIntersect(const Point2 &a, const Point2 &b, const Point2 &c, const Point2 &d, const PlanarLimits &l, bool &out, std::string &error)
    {
        if (!Limits(l, error))
            return false;
        IntPoint x{}, y{}, z{}, w{};
        if (!Convert(a, l, x, error) || !Convert(b, l, y, error) || !Convert(c, l, z, error) || !Convert(d, l, w, error))
            return false;
        if (x == y || z == w)
            return Fail(error, "polygon: zero segment");
        out = Intersects(x, y, z, w);
        return true;
    }
    bool Contains(std::span<const Point2> ring, const Point2 &point, const PlanarLimits &l, bool &out, std::string &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        IntPoint p{};
        if (!Convert(point, l, p, error))
            return false;
        bool inside = false;
        for (size_t i = 0; i < ring.size(); ++i) {
            IntPoint a{}, b{};
            if (!Convert(ring[i], l, a, error) || !Convert(ring[(i + 1) % ring.size()], l, b, error))
                return false;
            if (On(a, b, p)) {
                out = true;
                return true;
            }
            if ((a[1] > p[1]) != (b[1] > p[1])) {
                const auto side = Cross(a, b, p);
                if ((b[1] > a[1] && side > 0) || (b[1] < a[1] && side < 0))
                    inside = !inside;
            }
        }
        out = inside;
        return true;
    }
    bool ClipHalfPlane(std::span<const Point2> ring, const Point2 &a, const Point2 &b, const PlanarLimits &l, Ring &out, std::string &error)
    {
        if (!ValidateRing(ring, l, true, error))
            return false;
        IntPoint ia{}, ib{};
        if (!Convert(a, l, ia, error) || !Convert(b, l, ib, error))
            return false;
        if (ia == ib)
            return Fail(error, "polygon: zero clip line");
        const Point2 ca{ia[0] * l.grid, ia[1] * l.grid}, cb{ib[0] * l.grid, ib[1] * l.grid};
        Ring         snapped;
        if (!SnapRing(ring, l, snapped, error))
            return false;
        Ring       result;
        const auto append = [&](const Point2 &p) {
            IntPoint q{};
            if (!Convert(p, l, q, error))
                return false;
            const Point2 x{q[0] * l.grid, q[1] * l.grid};
            if (result.empty() || result.back() != x)
                result.push_back(x);
            return result.size() <= l.maxVertices || Fail(error, "polygon: clipped capacity exceeded");
        };
        for (size_t i = 0; i < snapped.size(); ++i) {
            const auto &x = snapped[i], &y = snapped[(i + 1) % snapped.size()];
            const auto  dx = Cross(ca, cb, x), dy = Cross(ca, cb, y);
            if (dx >= 0 && !append(x))
                return false;
            if ((dx < 0 && dy > 0) || (dx > 0 && dy < 0)) {
                const auto u = dx / (dx - dy);
                if (!append({x[0] + (y[0] - x[0]) * u, x[1] + (y[1] - x[1]) * u}))
                    return false;
            }
        }
        if (result.size() > 1 && result.front() == result.back())
            result.pop_back();
        if (result.size() < 3 || std::abs(SignedArea(result)) < l.grid * l.grid * .25)
            result.clear();
        else if (!ValidateRing(result, l, true, error))
            return false;
        out = std::move(result);
        return true;
    }
    bool Triangulate(std::span<const Point2> ring, const PlanarLimits &l, std::vector<Triangle> &out, std::string &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        std::vector<IntPoint> q(ring.size());
        for (size_t i = 0; i < ring.size(); ++i)
            if (!Convert(ring[i], l, q[i], error))
                return false;
        std::vector<uint32_t> remaining(q.size());
        std::iota(remaining.begin(), remaining.end(), 0u);
        // Use exact int64 predicates and reflex-only AABB tests to prevent FP ear stalls.
        std::vector<uint32_t> reflex;
        const auto            refreshReflex = [&] {
            reflex.clear();
            const size_t n = remaining.size();
            for (size_t i = 0; i < n; ++i) {
                const auto a = remaining[(i + n - 1) % n], b = remaining[i], c = remaining[(i + 1) % n];
                if (Cross(q[a], q[b], q[c]) <= 0)
                    reflex.push_back(b);
            }
        };
        refreshReflex();
        std::vector<Triangle> result;
        result.reserve(q.size() - 2);
        while (remaining.size() > 3) {
            bool         removed = false;
            const size_t n       = remaining.size();
            for (size_t i = 0; i < n; ++i) {
                const auto a = remaining[(i + n - 1) % n], b = remaining[i], c = remaining[(i + 1) % n];
                const auto area = Cross(q[a], q[b], q[c]);
                if (area == 0) {
                    const int64_t dot = (q[b][0] - q[a][0]) * (q[c][0] - q[b][0]) + (q[b][1] - q[a][1]) * (q[c][1] - q[b][1]);
                    if (dot > 0) {
                        remaining.erase(remaining.begin() + static_cast<ptrdiff_t>(i));
                        removed = true;
                        break;
                    }
                    continue;
                }
                if (area < 0)
                    continue;
                const int64_t minX = std::min({q[a][0], q[b][0], q[c][0]}), maxX = std::max({q[a][0], q[b][0], q[c][0]});
                const int64_t minY = std::min({q[a][1], q[b][1], q[c][1]}), maxY = std::max({q[a][1], q[b][1], q[c][1]});
                bool          occupied = false;
                for (const auto j : reflex) {
                    if (j == a || j == b || j == c)
                        continue;
                    if (q[j][0] < minX || q[j][0] > maxX || q[j][1] < minY || q[j][1] > maxY)
                        continue;
                    if (Cross(q[a], q[b], q[j]) >= 0 && Cross(q[b], q[c], q[j]) >= 0 && Cross(q[c], q[a], q[j]) >= 0) {
                        occupied = true;
                        break;
                    }
                }
                if (occupied)
                    continue;
                result.push_back({a, b, c});
                remaining.erase(remaining.begin() + static_cast<ptrdiff_t>(i));
                removed = true;
                break;
            }
            if (!removed)
                return Fail(error, "polygon: triangulation stalled");
            refreshReflex();
        }
        if (remaining.size() != 3 || Cross(q[remaining[0]], q[remaining[1]], q[remaining[2]]) <= 0)
            return Fail(error, "polygon: degenerate final triangle");
        result.push_back({remaining[0], remaining[1], remaining[2]});
        out = std::move(result);
        return true;
    }
} // namespace sky::geometry
