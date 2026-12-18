//
// Created on 2026/12/13.
//

#include "CityLayoutInternal.h"

namespace sky::pcg::city::v2::detail {
    namespace {
        double PointSegmentDistanceSq(Point2 p, Point2 a, Point2 b)
        {
            const auto ab = Sub(b, a);
            const auto ap = Sub(p, a);
            const auto dd = Dot(ab, ab);
            if (dd <= 1e-18)
                return Dot(ap, ap);
            const auto t = std::clamp(Dot(ap, ab) / dd, 0.0, 1.0);
            const auto d = Sub(p, Add(a, Mul(ab, t)));
            return Dot(d, d);
        }
        bool PointInSimplePolygon(const Ring &polygon, Point2 p)
        {
            bool inside = false;
            for (size_t i = 0; i < polygon.size(); ++i) {
                const auto &a = polygon[i], &b = polygon[(i + 1) % polygon.size()];
                if ((a[1] > p[1]) != (b[1] > p[1])) {
                    const auto side = Cross2(a, b, p);
                    if ((b[1] > a[1] && side > 0) || (b[1] < a[1] && side < 0))
                        inside = !inside;
                }
            }
            return inside;
        }
        bool FastSegmentsIntersect(Point2 a, Point2 b, Point2 c, Point2 d)
        {
            if (std::max(a[0], b[0]) < std::min(c[0], d[0]) || std::max(c[0], d[0]) < std::min(a[0], b[0]) ||
                std::max(a[1], b[1]) < std::min(c[1], d[1]) || std::max(c[1], d[1]) < std::min(a[1], b[1]))
                return false;
            const auto x = Cross2(a, b, c), y = Cross2(a, b, d), z = Cross2(c, d, a), w = Cross2(c, d, b);
            return ((x <= 0 && y >= 0) || (x >= 0 && y <= 0)) && ((z <= 0 && w >= 0) || (z >= 0 && w <= 0));
        }
        bool FastBoxClear(const Ring &polygon, const std::array<Point2, 4> &candidate, double minClearSq)
        {
            for (const auto &corner : candidate)
                if (!PointInSimplePolygon(polygon, corner))
                    return false;
            for (size_t i = 0; i < 4; ++i) {
                const auto &c0 = candidate[i], &c1 = candidate[(i + 1) & 3];
                for (size_t j = 0; j < polygon.size(); ++j) {
                    const auto &p0 = polygon[j], &p1 = polygon[(j + 1) % polygon.size()];
                    if (FastSegmentsIntersect(c0, c1, p0, p1) || PointSegmentDistanceSq(c0, p0, p1) < minClearSq ||
                        PointSegmentDistanceSq(p0, c0, c1) < minClearSq)
                        return false;
                }
            }
            return true;
        }
        bool ValidFootprintBox(const Ring &polygon, const Ring &candidate, double setback, std::string &why)
        {
            const auto minClearance = std::max(0.0, setback - kPlanarLimits.grid * 2.0);
            const auto minClearSq   = minClearance * minClearance;
            for (const auto &corner : candidate) {
                bool inside = false;
                if (!geometry::Contains(polygon, corner, kPlanarLimits, inside, why))
                    return false;
                if (!inside)
                    return false;
            }
            for (size_t i = 0; i < candidate.size(); ++i) {
                const auto &c0 = candidate[i], &c1 = candidate[(i + 1) % candidate.size()];
                for (size_t j = 0; j < polygon.size(); ++j) {
                    const auto &p0 = polygon[j], &p1 = polygon[(j + 1) % polygon.size()];
                    bool        intersects = false;
                    if (!geometry::SegmentsIntersect(c0, c1, p0, p1, kPlanarLimits, intersects, why))
                        return false;
                    if (intersects)
                        return false;
                    if (PointSegmentDistanceSq(c0, p0, p1) < minClearSq || PointSegmentDistanceSq(p0, c0, c1) < minClearSq)
                        return false;
                }
            }
            return true;
        }
    } // namespace

    bool SolveLotFootprint(Lot &lot, double setback, Diagnostic &error)
    {
        const auto &front  = lot.fronts[lot.primary];
        auto        axis   = Sub(front.b, front.a);
        const auto  length = Length(axis);
        if (length <= setback * 2 + 3)
            return Fail(error, "lots", "width", lot.id, "frontage", "frontage cannot fit a building");
        axis = Mul(axis, 1 / length);
        {
            Ring                  simple, inset;
            std::vector<double>   offsets;
            std::vector<uint32_t> owners;
            std::string           why;
            if (geometry::SimplifyRing(lot.polygon, kPlanarLimits, simple, why) && geometry::ValidateRing(simple, kPlanarLimits, true, why)) {
                offsets.assign(simple.size(), setback);
                if (geometry::ClipInsetConvex(simple, offsets, kPlanarLimits, inset, owners, why) &&
                    geometry::SimplifyRing(inset, kPlanarLimits, inset, why) && inset.size() == 4) {
                    bool healthyAngles = true;
                    for (size_t i = 0; i < 4; ++i) {
                        const auto e0 = Sub(inset[(i + 1) & 3], inset[i]);
                        const auto e1 = Sub(inset[(i + 2) & 3], inset[(i + 1) & 3]);
                        const auto l0 = Length(e0), l1 = Length(e1);
                        if (l0 < 3.0 - kPlanarLimits.grid || l1 < 3.0 - kPlanarLimits.grid || std::abs(Dot(e0, e1)) > 0.35 * l0 * l1)
                            healthyAngles = false;
                    }
                    if (healthyAngles) {
                        size_t primary = 0;
                        double best    = -2;
                        for (size_t i = 0; i < inset.size(); ++i) {
                            const auto edge      = Sub(inset[(i + 1) % inset.size()], inset[i]);
                            const auto alignment = Dot(edge, axis) / Length(edge);
                            if (alignment > best) {
                                best    = alignment;
                                primary = i;
                            }
                        }
                        std::rotate(inset.begin(), inset.begin() + static_cast<ptrdiff_t>(primary), inset.end());
                        lot.footprint = std::move(inset);
                        return true;
                    }
                }
            }
        }
        const auto  inward = Left(axis);
        const auto  world  = [&](double u, double v) { return Add(Mul(axis, u), Mul(inward, v)); };
        double      uMin = Dot(lot.polygon[0], axis), uMax = uMin;
        double      vMin = Dot(lot.polygon[0], inward), vMax = vMin;
        Point2      centroid{};
        const auto &origin = lot.polygon[0];
        for (size_t i = 0; i < lot.polygon.size(); ++i) {
            const auto &a = lot.polygon[i], &b = lot.polygon[(i + 1) % lot.polygon.size()];
            const auto  u = Dot(a, axis), v = Dot(a, inward);
            uMin          = std::min(uMin, u);
            uMax          = std::max(uMax, u);
            vMin          = std::min(vMin, v);
            vMax          = std::max(vMax, v);
            const auto ra = Sub(a, origin), rb = Sub(b, origin);
            centroid = Add(centroid, Mul(Add(ra, rb), ra[0] * rb[1] - ra[1] * rb[0]));
        }
        const auto polyArea = geometry::SignedArea(lot.polygon);
        if (polyArea <= 0)
            return Fail(error, "lots", "polygon", lot.id, "polygon", "degenerate parcel polygon");
        centroid                  = Add(origin, Mul(centroid, 1 / (6 * polyArea)));
        const double uLoBound     = uMin + setback, uHiBound = uMax - setback;
        double       vLoBound     = vMin + setback;
        const double vHiBound     = vMax - setback;
        const bool   reflexCorner = lot.corner && lot.fronts.size() >= 2 && Cross2(lot.fronts[0].a, lot.fronts[0].b, lot.fronts[1].b) < -1e-6;
        if (reflexCorner)
            vLoBound = std::max(vLoBound, std::min(Dot(front.a, inward), Dot(front.b, inward)) + setback);
        if (uHiBound - uLoBound < 3.0 || vHiBound - vLoBound < 3.0)
            return Fail(error, "lots", "footprint", lot.id, "setback", "no supported rectangular footprint fits the parcel");
        const auto makeBox = [&](double u0, double u1, double v0, double v1) {
            return std::array<Point2, 4>{world(u0, v0), world(u1, v0), world(u1, v1), world(u0, v1)};
        };
        const double minClear   = std::max(0.0, setback - kPlanarLimits.grid * 1.5);
        const double minClearSq = minClear * minClear;
        std::string  polyConvexWhy;
        const bool   polyConvex = geometry::ValidateRing(lot.polygon, kPlanarLimits, true, polyConvexWhy);
        // For convex parcels, half-plane checks on the 4 box corners are exact and avoid segment distance loops.
        struct HalfPlane {
            double nx = 0, ny = 0, rhs = 0;
        };
        std::vector<HalfPlane> planes;
        if (polyConvex) {
            planes.reserve(lot.polygon.size());
            for (size_t j = 0; j < lot.polygon.size(); ++j) {
                const auto &p0 = lot.polygon[j], &p1 = lot.polygon[(j + 1) % lot.polygon.size()];
                const auto  e  = Sub(p1, p0);
                const auto  el = Length(e);
                if (el > 1e-12) {
                    const auto n = Mul(Left(e), 1.0 / el);
                    planes.push_back({n[0], n[1], Dot(n, p0) + minClear});
                }
            }
        }
        const auto pointClear = [&](Point2 p) {
            if (polyConvex) {
                for (const auto &hp : planes)
                    if (hp.nx * p[0] + hp.ny * p[1] < hp.rhs + kPlanarLimits.grid * 1.5)
                        return false;
                return true;
            }
            if (!PointInSimplePolygon(lot.polygon, p))
                return false;
            const auto minSq = setback * setback;
            for (size_t j = 0; j < lot.polygon.size(); ++j)
                if (PointSegmentDistanceSq(p, lot.polygon[j], lot.polygon[(j + 1) % lot.polygon.size()]) < minSq)
                    return false;
            return true;
        };
        std::vector<std::array<double, 2>> seeds;
        const double                       cU = Dot(centroid, axis), cV = Dot(centroid, inward);
        if (cV >= vLoBound + 0.02 && cV <= vHiBound - 0.02)
            seeds.push_back({cU, cV});
        const uint32_t gridN = polyConvex ? 3u : 5u;
        for (uint32_t iy = 1; iy <= gridN; ++iy)
            for (uint32_t ix = 1; ix <= gridN; ++ix)
                seeds.push_back(
                    {uLoBound + (uHiBound - uLoBound) * ix / (gridN + 1.0), vLoBound + (vHiBound - vLoBound) * iy / (gridN + 1.0)});
        const auto boxOk = [&](double u0, double u1, double v0, double v1) {
            if (u1 - u0 < 0.02 || v1 - v0 < 0.02)
                return false;
            const auto box = makeBox(u0, u1, v0, v1);
            if (polyConvex) {
                for (const auto &c : box)
                    for (const auto &hp : planes)
                        if (hp.nx * c[0] + hp.ny * c[1] < hp.rhs)
                            return false;
                return true;
            }
            return FastBoxClear(lot.polygon, box, minClearSq);
        };
        const auto expandSide = [&](double &bound, double target, auto test) {
            double       lo    = 0.0, hi = 1.0;
            const double start = bound;
            for (uint32_t step = 0; step < 14; ++step) {
                const auto mid = (lo + hi) * 0.5;
                bound          = start + (target - start) * mid;
                if (test())
                    lo = mid;
                else
                    hi = mid;
            }
            bound = start + (target - start) * lo;
        };
        bool   foundBest = false;
        double bestArea = 0.0, bestV0 = vHiBound, bestWidth = 0.0;
        Ring   bestFootprint;
        const auto consider = [&](double u0, double u1, double v0, double v1) {
            if (u1 - u0 < 3.0 || v1 - v0 < 3.0)
                return;
            const auto  arr = makeBox(u0, u1, v0, v1);
            const Ring  candidate(arr.begin(), arr.end());
            Ring        snapped;
            std::string why;
            if (!geometry::SnapRing(candidate, kPlanarLimits, snapped, why) || !geometry::ValidateRing(snapped, kPlanarLimits, true, why) ||
                !ValidFootprintBox(lot.polygon, snapped, setback, why))
                return;
            const auto width = Length(Sub(snapped[1], snapped[0]));
            const auto depth = Length(Sub(snapped[2], snapped[1]));
            if (width < 3.0 - kPlanarLimits.grid || depth < 3.0 - kPlanarLimits.grid)
                return;
            const auto area = geometry::SignedArea(snapped);
            if (!foundBest || area > bestArea + 1e-4 || (std::abs(area - bestArea) <= 1e-4 && v0 < bestV0 - 1e-4) ||
                (std::abs(area - bestArea) <= 1e-4 && std::abs(v0 - bestV0) <= 1e-4 && width > bestWidth + 1e-4)) {
                foundBest     = true;
                bestArea      = area;
                bestV0        = v0;
                bestWidth     = width;
                bestFootprint = std::move(snapped);
            }
        };
        for (const auto &seed : seeds) {
            if (!pointClear(world(seed[0], seed[1])))
                continue;
            constexpr double initHalf = 0.02;
            if (!boxOk(seed[0] - initHalf, seed[0] + initHalf, seed[1] - initHalf, seed[1] + initHalf))
                continue;
            for (uint32_t variant = 0; variant < 4; ++variant) {
                double     u0 = seed[0] - initHalf, u1 = seed[0] + initHalf;
                double     v0 = seed[1] - initHalf, v1 = seed[1] + initHalf;
                const auto ok = [&] { return boxOk(u0, u1, v0, v1); };
                // Variant 0/1 snap front first; variant 2 scales jointly; variant 3 widens u before snapping v0 for inward curves.
                if (variant == 0) {
                    expandSide(v0, vLoBound, ok);
                    if (lot.corner) {
                        if (lot.primary == 0)
                            expandSide(u1, uHiBound, ok);
                        else
                            expandSide(u0, uLoBound, ok);
                    }
                    expandSide(u0, uLoBound, ok);
                    expandSide(u1, uHiBound, ok);
                    expandSide(v1, vHiBound, ok);
                } else if (variant == 1) {
                    expandSide(v0, vLoBound, ok);
                    expandSide(v1, vHiBound, ok);
                    expandSide(u0, uLoBound, ok);
                    expandSide(u1, uHiBound, ok);
                } else if (variant == 2) {
                    const double su0 = u0, su1 = u1, sv0 = v0, sv1 = v1;
                    double       lo = 0.0, hi = 1.0;
                    for (uint32_t step = 0; step < 14; ++step) {
                        const auto mid = (lo + hi) * 0.5;
                        u0             = su0 + (uLoBound - su0) * mid;
                        u1             = su1 + (uHiBound - su1) * mid;
                        v0             = sv0 + (vLoBound - sv0) * mid;
                        v1             = sv1 + (vHiBound - sv1) * mid;
                        if (ok())
                            lo = mid;
                        else
                            hi = mid;
                    }
                    u0 = su0 + (uLoBound - su0) * lo;
                    u1 = su1 + (uHiBound - su1) * lo;
                    v0 = sv0 + (vLoBound - sv0) * lo;
                    v1 = sv1 + (vHiBound - sv1) * lo;
                    expandSide(v0, vLoBound, ok);
                    expandSide(u0, uLoBound, ok);
                    expandSide(u1, uHiBound, ok);
                    expandSide(v1, vHiBound, ok);
                } else {
                    expandSide(u0, uLoBound, ok);
                    expandSide(u1, uHiBound, ok);
                    expandSide(v0, vLoBound, ok);
                    expandSide(v1, vHiBound, ok);
                    expandSide(u0, uLoBound, ok);
                    expandSide(u1, uHiBound, ok);
                }
                consider(u0, u1, v0, v1);
            }
        }
        if (!foundBest)
            return Fail(error, "lots", "footprint", lot.id, "setback", "no supported rectangular footprint fits the parcel");
        lot.footprint = std::move(bestFootprint);
        return true;
    }
} // namespace sky::pcg::city::v2::detail
