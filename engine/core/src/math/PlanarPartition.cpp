//
// Created on 2026/12/13.
//

#include <core/math/PlanarGeometry.h>

#include "PlanarGeometryInternal.h"

namespace sky::geometry {
    using namespace detail;

    bool MinimumAreaOBB(std::span<const Point2> ring, const PlanarLimits &l, OrientedBox &output, std::string &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        std::vector<IntPoint> pts(ring.size());
        for (size_t i = 0; i < ring.size(); ++i)
            if (!Convert(ring[i], l, pts[i], error))
                return false;
        std::sort(pts.begin(), pts.end(), [](const IntPoint &a, const IntPoint &b) { return a[0] < b[0] || (a[0] == b[0] && a[1] < b[1]); });
        pts.erase(std::unique(pts.begin(), pts.end()), pts.end());
        if (pts.size() < 3)
            return Fail(error, "polygon: degenerate convex hull");
        // Andrew's monotone chain on exact integer coordinates yields a strictly convex CCW hull.
        std::vector<IntPoint> hull;
        hull.reserve(pts.size() * 2);
        for (const auto &p : pts) {
            while (hull.size() >= 2 && Cross(hull[hull.size() - 2], hull.back(), p) <= 0)
                hull.pop_back();
            hull.push_back(p);
        }
        const size_t lowerSize = hull.size();
        for (size_t i = pts.size(); i > 0; --i) {
            const auto &p = pts[i - 1];
            while (hull.size() > lowerSize && Cross(hull[hull.size() - 2], hull.back(), p) <= 0)
                hull.pop_back();
            hull.push_back(p);
        }
        if (hull.size() > 1)
            hull.pop_back();
        if (hull.size() < 3)
            return Fail(error, "polygon: collinear convex hull");

        const size_t h = hull.size();
        Ring         hf(h);
        for (size_t i = 0; i < h; ++i)
            hf[i] = {hull[i][0] * l.grid, hull[i][1] * l.grid};

        const auto dot2 = [](const Point2 &a, const Point2 &b) { return a[0] * b[0] + a[1] * b[1]; };
        size_t     r = 0, t = 0, leftIdx = 0;
        {
            const Point2 e{hf[1][0] - hf[0][0], hf[1][1] - hf[0][1]};
            const double el = std::hypot(e[0], e[1]);
            const Point2 u{e[0] / el, e[1] / el}, v{-u[1], u[0]};
            for (size_t i = 1; i < h; ++i) {
                if (dot2(hf[i], u) > dot2(hf[r], u))
                    r = i;
                if (dot2(hf[i], v) > dot2(hf[t], v))
                    t = i;
                if (dot2(hf[i], u) < dot2(hf[leftIdx], u))
                    leftIdx = i;
            }
        }

        bool        hasBest  = false;
        double      bestArea = 0;
        OrientedBox best{};
        for (size_t i = 0; i < h; ++i) {
            const auto  &p0 = hf[i], &p1 = hf[(i + 1) % h];
            const Point2 e{p1[0] - p0[0], p1[1] - p0[1]};
            const double el = std::hypot(e[0], e[1]);
            Point2       u{e[0] / el, e[1] / el}, v{-u[1], u[0]};
            for (size_t steps = 0; steps < h && dot2(hf[(r + 1) % h], u) > dot2(hf[r], u) + 1e-12; ++steps)
                r = (r + 1) % h;
            for (size_t steps = 0; steps < h && dot2(hf[(t + 1) % h], v) > dot2(hf[t], v) + 1e-12; ++steps)
                t = (t + 1) % h;
            for (size_t steps = 0; steps < h && dot2(hf[(leftIdx + 1) % h], u) < dot2(hf[leftIdx], u) - 1e-12; ++steps)
                leftIdx = (leftIdx + 1) % h;

            const double minU  = dot2(hf[leftIdx], u);
            const double maxU  = dot2(hf[r], u);
            const double minV  = dot2(p0, v);
            const double maxV  = dot2(hf[t], v);
            double       halfU = (maxU - minU) * .5;
            double       halfV = (maxV - minV) * .5;
            const double midU  = (minU + maxU) * .5;
            const double midV  = (minV + maxV) * .5;
            const Point2 center{u[0] * midU + v[0] * midV, u[1] * midU + v[1] * midV};
            if (halfV > halfU + 1e-12) {
                std::swap(halfU, halfV);
                const Point2 nu = v;
                v               = {-nu[1], nu[0]};
                u               = nu;
            }
            if (u[0] < -1e-12 || (std::abs(u[0]) <= 1e-12 && u[1] < 0)) {
                u = {-u[0], -u[1]};
                v = {-v[0], -v[1]};
            }
            const double area = 4.0 * halfU * halfV;
            const bool   betterTie =
                std::abs(area - bestArea) <= 1e-9 &&
                (u[0] > best.axisU[0] + 1e-12 || (std::abs(u[0] - best.axisU[0]) <= 1e-12 && u[1] > best.axisU[1] + 1e-12));
            if (!hasBest || area < bestArea - 1e-9 || betterTie) {
                hasBest  = true;
                bestArea = area;
                best     = {center, u, v, halfU, halfV};
            }
        }
        output = best;
        return true;
    }
    bool SplitSimplePolygon(std::span<const Point2> ring,
                            const Point2           &a,
                            const Point2           &b,
                            const PlanarLimits     &l,
                            std::vector<Ring>      &leftLoops,
                            std::vector<Ring>      &rightLoops,
                            std::string            &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        IntPoint ia{}, ib{};
        if (!Convert(a, l, ia, error) || !Convert(b, l, ib, error))
            return false;
        const double dx  = b[0] - a[0], dy = b[1] - a[1];
        const double len = std::hypot(dx, dy);
        if (!std::isfinite(len) || len <= 1e-9)
            return Fail(error, "polygon: zero split line");
        Ring snapped;
        if (!SnapRing(ring, l, snapped, error))
            return false;

        const auto clipHalf = [&](const Point2 &origin, const Point2 &dir, std::vector<Ring> &out) -> bool {
            out.clear();
            const Point2 normal{-dir[1], dir[0]};
            // Perturb infinitesimally into the kept half so collinear or tangent edges cross cleanly.
            double delta = std::min(1e-6, l.grid * 1e-3);
            for (int attempt = 0; attempt < 32; ++attempt) {
                bool clear = true;
                for (const auto &p : snapped) {
                    const double s = (p[0] - origin[0]) * normal[0] + (p[1] - origin[1]) * normal[1] - delta;
                    if (std::abs(s) < 1e-9) {
                        clear = false;
                        break;
                    }
                }
                if (clear)
                    break;
                delta *= 1.37;
            }
            const size_t        n = snapped.size();
            std::vector<double> side(n);
            bool                anyIn = false, anyOut = false;
            for (size_t i = 0; i < n; ++i) {
                side[i] = (snapped[i][0] - origin[0]) * normal[0] + (snapped[i][1] - origin[1]) * normal[1] - delta;
                anyIn |= side[i] > 0;
                anyOut |= side[i] < 0;
            }
            if (!anyIn)
                return true;
            if (!anyOut) {
                out.push_back(snapped);
                return true;
            }
            enum class NodeKind { NORMAL, ENTER, EXIT };
            struct SplitNode {
                Point2   p{};
                NodeKind kind  = NodeKind::NORMAL;
                double   coord = 0;
            };
            std::vector<SplitNode> nodes;
            nodes.reserve(n + 16);
            std::vector<size_t> crossings;
            for (size_t i = 0; i < n; ++i) {
                const size_t next = (i + 1) % n;
                if (side[i] > 0)
                    nodes.push_back({snapped[i], NodeKind::NORMAL, 0});
                if ((side[i] > 0 && side[next] < 0) || (side[i] < 0 && side[next] > 0)) {
                    const double t = side[i] / (side[i] - side[next]);
                    const Point2 pt{snapped[i][0] + (snapped[next][0] - snapped[i][0]) * t,
                                    snapped[i][1] + (snapped[next][1] - snapped[i][1]) * t};
                    const double coord = (pt[0] - origin[0]) * dir[0] + (pt[1] - origin[1]) * dir[1];
                    crossings.push_back(nodes.size());
                    nodes.push_back({pt, side[i] > 0 ? NodeKind::EXIT : NodeKind::ENTER, coord});
                }
            }
            if (crossings.empty() || (crossings.size() & 1u) != 0)
                return Fail(error, "polygon: odd split line crossing count");
            std::sort(crossings.begin(), crossings.end(), [&](size_t x, size_t y) { return nodes[x].coord < nodes[y].coord; });
            const size_t        m = nodes.size();
            std::vector<size_t> nextNode(m);
            for (size_t i = 0; i < m; ++i)
                nextNode[i] = (i + 1) % m;
            for (size_t j = 0; j < crossings.size(); j += 2) {
                if (nodes[crossings[j]].kind != NodeKind::EXIT || nodes[crossings[j + 1]].kind != NodeKind::ENTER)
                    return Fail(error, "polygon: non-alternating split crossings");
                nextNode[crossings[j]] = crossings[j + 1];
            }
            std::vector<bool> visited(m, false);
            for (size_t start = 0; start < m; ++start) {
                if (visited[start])
                    continue;
                Ring   raw;
                size_t cur = start;
                for (size_t guard = 0; guard <= m && !visited[cur]; ++guard) {
                    visited[cur] = true;
                    raw.push_back(nodes[cur].p);
                    cur = nextNode[cur];
                }
                if (cur != start)
                    return Fail(error, "polygon: split cycle failed to close");
                Ring clean;
                clean.reserve(raw.size());
                for (const auto &pt : raw) {
                    IntPoint q{};
                    if (!Convert(pt, l, q, error))
                        return false;
                    const Point2 sp{q[0] * l.grid, q[1] * l.grid};
                    if (clean.empty() || clean.back() != sp)
                        clean.push_back(sp);
                }
                if (clean.size() > 1 && clean.front() == clean.back())
                    clean.pop_back();
                if (!StripReversingSpikes(clean, nullptr, l, error))
                    return false;
                if (clean.size() < 3 || SignedArea(clean) <= l.grid * l.grid * .25)
                    continue;
                if (!ValidateRing(clean, l, false, error))
                    return false;
                out.push_back(std::move(clean));
            }
            return true;
        };

        const Point2      dir{dx / len, dy / len};
        const Point2      rev{-dir[0], -dir[1]};
        std::vector<Ring> leftOut, rightOut;
        if (!clipHalf(a, dir, leftOut) || !clipHalf(b, rev, rightOut))
            return false;
        leftLoops  = std::move(leftOut);
        rightLoops = std::move(rightOut);
        return true;
    }
} // namespace sky::geometry
