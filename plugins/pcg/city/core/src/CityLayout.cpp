//
// Created on 2026/12/02.
//

#include <pcg/city/CityLayout.h>

#include "CityLayoutInternal.h"
#include <map>
#include <set>

namespace sky::pcg::city::v2 {
    namespace {
        using namespace detail;

        struct SampledRoad {
            const Road         *source = nullptr;
            path::PathSampler   sampler;
            Ring                points;
            std::vector<Point2> normals;
            std::vector<double> distances;
            std::vector<double> elevations;
            Point2              startTangent{};
            Point2              endTangent{};
            bool                straight = false;
            double              cut[2]{};
        };
        struct HalfEdge {
            size_t road    = 0;
            bool   reverse = false;
        };
        struct JunctionSector {
            double              sLeft           = 0;
            double              sRight          = 0;
            double              bridgeElevation = 0;
            std::vector<Point2> bridge;
        };
        struct JunctionData {
            std::vector<HalfEdge>       edges;
            std::vector<JunctionSector> sectors;
            std::vector<double>         cuts;
            Ring                        polygon;
            std::vector<double>         vertexElevations;
            Box2                        box;
        };
        struct OffsetSample {
            Point2 point{};
            double d = 0;
        };

        std::string Origin(const HalfEdge &e, const std::vector<SampledRoad> &roads)
        {
            return e.reverse ? roads[e.road].source->end : roads[e.road].source->start;
        }
        std::string Destination(const HalfEdge &e, const std::vector<SampledRoad> &roads)
        {
            return e.reverse ? roads[e.road].source->start : roads[e.road].source->end;
        }
        Point2 Direction(const HalfEdge &e, const std::vector<SampledRoad> &roads)
        {
            return e.reverse ? Mul(roads[e.road].endTangent, -1.0) : roads[e.road].startTangent;
        }
        bool SampleRoadPoint(const path::PathSampler &sampler, double distance, Point2 &p, Point2 &normal, double &elevation, std::string &error)
        {
            path::PathSample sample;
            if (!sampler.Sample(distance, sample, error))
                return false;
            p         = {sample.position[0], sample.position[2]};
            elevation = sample.position[1];
            const Point2 tangent{sample.tangent[0], sample.tangent[2]};
            const auto   length = Length(tangent);
            if (length < 1e-8) {
                error = "non-planar tangent";
                return false;
            }
            normal = Mul(Left(tangent), 1 / length);
            return true;
        }
        bool HalfEdgeOffsetPoint(const HalfEdge                 &e,
                                 const std::vector<SampledRoad> &roads,
                                 double                          localDist,
                                 double                          signedSide,
                                 Point2                         &out,
                                 double                         &elevation,
                                 std::string                    &error)
        {
            const auto &road = roads[e.road];
            const auto  d    = e.reverse ? road.sampler.Length() - localDist : localDist;
            const auto  side = e.reverse ? -signedSide : signedSide;
            Point2      p{}, n{};
            if (!SampleRoadPoint(road.sampler, d, p, n, elevation, error))
                return false;
            out = Add(p, Mul(n, side * road.source->width * .5));
            return true;
        }
        bool BuildHalfEdgeOffsetPoly(const HalfEdge                 &e,
                                     const std::vector<SampledRoad> &roads,
                                     double                          signedSide,
                                     double                          maxLocalDist,
                                     std::vector<OffsetSample>      &out,
                                     std::string                    &why)
        {
            out.clear();
            const auto &road = roads[e.road];
            const auto  len  = road.sampler.Length();
            const auto  cap  = std::clamp(maxLocalDist, 0.0, len);
            Point2      p0{};
            double      elev = 0;
            if (!HalfEdgeOffsetPoint(e, roads, 0.0, signedSide, p0, elev, why))
                return false;
            out.push_back({p0, 0.0});
            if (!road.straight) {
                if (!e.reverse) {
                    for (size_t i = 1; i + 1 < road.distances.size(); ++i) {
                        const auto d = road.distances[i];
                        if (d > 1e-6 && d < cap - 1e-6)
                            out.push_back({Add(road.points[i], Mul(road.normals[i], signedSide * road.source->width * .5)), d});
                    }
                } else {
                    for (size_t i = road.distances.size() - 1; i > 1; --i) {
                        const auto idx = i - 1;
                        const auto d   = len - road.distances[idx];
                        if (d > 1e-6 && d < cap - 1e-6)
                            out.push_back({Add(road.points[idx], Mul(road.normals[idx], -signedSide * road.source->width * .5)), d});
                    }
                }
            }
            Point2 pEnd{};
            if (!HalfEdgeOffsetPoint(e, roads, cap, signedSide, pEnd, elev, why))
                return false;
            out.push_back({pEnd, cap});
            return true;
        }
        bool IntersectOffsetPolylines(const std::vector<OffsetSample> &a,
                                      const std::vector<OffsetSample> &b,
                                      Point2                          &hit,
                                      double                          &sA,
                                      double                          &sB)
        {
            bool   found = false;
            double best  = 1e18;
            for (size_t i = 0; i + 1 < a.size(); ++i) {
                const auto p0 = a[i].point, p1 = a[i + 1].point;
                const auto u = Sub(p1, p0);
                const Box2 ba{std::min(p0[0], p1[0]) - 1e-6, std::max(p0[0], p1[0]) + 1e-6, std::min(p0[1], p1[1]) - 1e-6,
                              std::max(p0[1], p1[1]) + 1e-6};
                for (size_t j = 0; j + 1 < b.size(); ++j) {
                    const auto q0 = b[j].point, q1 = b[j + 1].point;
                    const Box2 bb{std::min(q0[0], q1[0]) - 1e-6, std::max(q0[0], q1[0]) + 1e-6, std::min(q0[1], q1[1]) - 1e-6,
                                  std::max(q0[1], q1[1]) + 1e-6};
                    if (!BoxesOverlap(ba, bb))
                        continue;
                    const auto v     = Sub(q1, q0);
                    const auto denom = u[0] * v[1] - u[1] * v[0];
                    if (std::abs(denom) <= 1e-12)
                        continue;
                    const auto delta = Sub(q0, p0);
                    const auto ta    = (delta[0] * v[1] - delta[1] * v[0]) / denom;
                    const auto tb    = (delta[0] * u[1] - delta[1] * u[0]) / denom;
                    if (ta >= -1e-9 && ta <= 1.0 + 1e-9 && tb >= -1e-9 && tb <= 1.0 + 1e-9) {
                        const auto ca    = std::clamp(ta, 0.0, 1.0);
                        const auto cb    = std::clamp(tb, 0.0, 1.0);
                        const auto distA = a[i].d + (a[i + 1].d - a[i].d) * ca;
                        const auto distB = b[j].d + (b[j + 1].d - b[j].d) * cb;
                        if (distA + distB < best) {
                            found = true;
                            best  = distA + distB;
                            hit   = Lerp(p0, p1, ca);
                            sA    = distA;
                            sB    = distB;
                        }
                    }
                }
            }
            return found;
        }
        // Append interior adaptive knots on a half-edge offset strictly inside (dLo + margin, dHi - margin).
        void AppendHalfEdgeInteriorKnots(const HalfEdge                 &e,
                                         const std::vector<SampledRoad> &roads,
                                         double                          signedSide,
                                         double                          dLo,
                                         double                          dHi,
                                         bool                            backward,
                                         Ring                           &out,
                                         std::vector<double>            &outElev)
        {
            const auto &road = roads[e.road];
            if (road.straight || dHi - dLo <= 0.30)
                return;
            const auto                             len = road.sampler.Length();
            std::vector<std::pair<Point2, double>> pts;
            if (!e.reverse) {
                for (size_t i = 1; i + 1 < road.distances.size(); ++i) {
                    const auto d = road.distances[i];
                    if (d > dLo + 0.15 && d < dHi - 0.15)
                        pts.push_back({Add(road.points[i], Mul(road.normals[i], signedSide * road.source->width * .5)), road.elevations[i]});
                }
            } else {
                for (size_t i = road.distances.size() - 1; i > 1; --i) {
                    const auto idx = i - 1;
                    const auto d   = len - road.distances[idx];
                    if (d > dLo + 0.15 && d < dHi - 0.15)
                        pts.push_back({Add(road.points[idx], Mul(road.normals[idx], -signedSide * road.source->width * .5)), road.elevations[idx]});
                }
            }
            if (backward)
                for (auto it = pts.rbegin(); it != pts.rend(); ++it)
                    PushSnappedUniqueElev(out, outElev, it->first, it->second);
            else
                for (const auto &p : pts)
                    PushSnappedUniqueElev(out, outElev, p.first, p.second);
        }
        bool PolygonsOverlap(const Ring &a, const Box2 &ba, const Ring &b, const Box2 &bb, bool &overlap, std::string &why)
        {
            overlap = false;
            if (!BoxesOverlap(ba, bb))
                return true;
            for (size_t i = 0; i < a.size(); ++i) {
                const auto &a0 = a[i], &a1 = a[(i + 1) % a.size()];
                const Box2  ea{std::min(a0[0], a1[0]), std::max(a0[0], a1[0]), std::min(a0[1], a1[1]), std::max(a0[1], a1[1])};
                if (!BoxesOverlap(ea, bb))
                    continue;
                for (size_t j = 0; j < b.size(); ++j) {
                    const auto &b0 = b[j], &b1 = b[(j + 1) % b.size()];
                    const Box2  eb{std::min(b0[0], b1[0]), std::max(b0[0], b1[0]), std::min(b0[1], b1[1]), std::max(b0[1], b1[1])};
                    if (!BoxesOverlap(ea, eb))
                        continue;
                    bool hit = false;
                    if (!geometry::SegmentsIntersect(a0, a1, b0, b1, kPlanarLimits, hit, why))
                        return false;
                    if (hit) {
                        overlap = true;
                        return true;
                    }
                }
            }
            bool inside = false;
            if (!geometry::Contains(b, a[0], kPlanarLimits, inside, why))
                return false;
            if (inside) {
                overlap = true;
                return true;
            }
            if (!geometry::Contains(a, b[0], kPlanarLimits, inside, why))
                return false;
            overlap = inside;
            return true;
        }

        bool ValidateAndSampleRoads(const Network                          &network,
                                    std::map<std::string, const Node *>    &nodes,
                                    std::vector<SampledRoad>               &roads,
                                    Diagnostic                             &error)
        {
            const auto &profile = network.profile;
            if (network.nodes.size() < 3 || network.roads.size() < 3)
                return Fail(error, "roads", "capacity", "network", "nodes/roads", "network requires at least 3 nodes and 3 roads");
            for (const auto v : {profile.frontage, profile.depth, profile.cornerWidth, profile.setback, profile.curbHeight})
                if (!std::isfinite(v) || v <= 0 || v > 200)
                    return Fail(error, "roads", "profile", "network", "profile", "invalid positive planning dimension");
            if (profile.subdivision >= SubdivisionMode::END)
                return Fail(error, "roads", "profile", "network", "subdivision", "unsupported block subdivision mode");
            if (!std::isfinite(profile.maxGrade) || profile.maxGrade < 0 || profile.maxGrade > 0.35)
                return Fail(error, "roads", "profile", "network", "maxGrade", "invalid maximum road grade");
            if (profile.frontage < 3 || profile.depth < 1 || profile.cornerWidth < 3 || profile.setback < .1 || profile.curbHeight < .01 ||
                profile.curbHeight > 1)
                return Fail(error, "roads", "profile", "network", "dimensions", "planning dimensions are below supported precision or clearance");
            const double maxCoord = kPlanarLimits.maxCoordinate;
            for (const auto &node : network.nodes) {
                if (!Identifier(node.id) || !nodes.emplace(node.id, &node).second || !std::isfinite(node.position[0]) ||
                    !std::isfinite(node.position[1]) || !std::isfinite(node.elevation) || std::abs(node.position[0]) > maxCoord ||
                    std::abs(node.position[1]) > maxCoord || std::abs(node.elevation) > 2000.0 ||
                    (profile.maxGrade == 0 && std::abs(node.elevation) > 1e-8))
                    return Fail(error, "roads", "node", node.id, "position/id", "invalid or duplicate node");
            }
            std::set<std::string>                         ids;
            std::set<std::pair<std::string, std::string>> endpointPairs;
            std::string                                   why;
            roads.reserve(network.roads.size());
            for (const auto &road : network.roads) {
                if (!Identifier(road.id) || !ids.insert(road.id).second || !nodes.contains(road.start) || !nodes.contains(road.end) ||
                    road.start == road.end ||
                    !endpointPairs.emplace(std::min(road.start, road.end), std::max(road.start, road.end)).second ||
                    !std::isfinite(road.width) || road.width < 4 || road.width > 60 || !std::isfinite(road.sidewalk) || road.sidewalk < 1 ||
                    road.sidewalk > 15)
                    return Fail(error, "roads", "edge", road.id, "section/endpoints", "invalid, duplicate or parallel road edge");
                SampledRoad sampled;
                sampled.source = &road;
                if (road.path.closed || !sampled.sampler.Build(road.path, profile.sampling, why))
                    return Fail(error, "roads", "path", road.id, "path", road.path.closed ? "edge path must be open" : why);
                for (const auto &segment : road.path.segments)
                    for (const auto &point : segment.control)
                        if (!std::isfinite(point[0]) || !std::isfinite(point[1]) || !std::isfinite(point[2]) || std::abs(point[0]) > maxCoord ||
                            std::abs(point[2]) > maxCoord || (profile.maxGrade == 0 ? std::abs(point[1]) > 1e-8 : std::abs(point[1]) > 2000.0))
                            return Fail(error, "roads", "non-planar", road.id, "control",
                                        profile.maxGrade == 0 ? "only planar bounded roads are supported" : "road control elevation outside bounds");
                const auto length = sampled.sampler.Length();
                if (length < road.width * 4)
                    return Fail(error, "roads", "short", road.id, "length", "road cannot fit separated junctions");
                if (sampled.sampler.MaxCurvature() * (road.width * .5 + road.sidewalk) >= .95)
                    return Fail(error, "roads", "curvature", road.id, "path", "curve radius is too tight for road and sidewalk width");
                const auto &knots = sampled.sampler.Knots();
                if (knots.size() < 2 || knots.size() > profile.sampling.maxSamples)
                    return Fail(error, "roads", "capacity", road.id, "samples", "road tessellation capacity exceeded");

                Ring                rawPoints;
                std::vector<Point2> rawTangents, rawNormals;
                std::vector<double> rawDistances, rawElevations;
                rawPoints.reserve(knots.size());
                rawTangents.reserve(knots.size());
                rawNormals.reserve(knots.size());
                rawDistances.reserve(knots.size());
                rawElevations.reserve(knots.size());
                for (const auto &k : knots) {
                    const Point2 pos{k.position[0], k.position[2]};
                    const Point2 t{k.tangent[0], k.tangent[2]};
                    const auto   tl = Length(t);
                    if (tl < 1e-8)
                        return Fail(error, "roads", "sampling", road.id, "path", "non-planar tangent");
                    if (profile.maxGrade > 0 && std::abs(k.tangent[1]) / tl > profile.maxGrade + 1e-6)
                        return Fail(error, "roads", "grade", road.id, "path", "road slope exceeds maxGrade");
                    const auto unit = Mul(t, 1.0 / tl);
                    rawPoints.push_back(pos);
                    rawTangents.push_back(unit);
                    rawNormals.push_back(Left(unit));
                    rawDistances.push_back(k.distance);
                    rawElevations.push_back(k.position[1]);
                }
                if (Length(Sub(rawPoints.front(), nodes.at(road.start)->position)) > .0005 ||
                    Length(Sub(rawPoints.back(), nodes.at(road.end)->position)) > .0005 ||
                    std::abs(rawElevations.front() - nodes.at(road.start)->elevation) > .0005 ||
                    std::abs(rawElevations.back() - nodes.at(road.end)->elevation) > .0005)
                    return Fail(error, "roads", "endpoint", road.id, "path", "path endpoints must match authored nodes");

                sampled.startTangent = rawTangents.front();
                sampled.endTangent   = rawTangents.back();
                bool       straight  = true;
                const auto chord     = Sub(rawPoints.back(), rawPoints.front());
                const auto chordLen  = Length(chord);
                if (chordLen < 1e-8)
                    straight = false;
                else {
                    const auto   chordUnit = Mul(chord, 1.0 / chordLen);
                    const double y0        = rawElevations.front();
                    const double dy        = rawElevations.back() - y0;
                    for (size_t i = 0; i < rawPoints.size(); ++i) {
                        const auto   rel  = Sub(rawPoints[i], rawPoints.front());
                        const double expY = y0 + dy * (rawDistances[i] / length);
                        if (std::abs(rel[0] * chordUnit[1] - rel[1] * chordUnit[0]) > 1e-7 || Dot(rawTangents[i], chordUnit) < 1.0 - 1e-10 ||
                            std::abs(rawElevations[i] - expY) > 1e-4) {
                            straight = false;
                            break;
                        }
                    }
                }
                sampled.straight = straight;
                if (straight) {
                    sampled.points     = {rawPoints.front(), rawPoints.back()};
                    sampled.normals    = {rawNormals.front(), rawNormals.back()};
                    sampled.distances  = {rawDistances.front(), rawDistances.back()};
                    sampled.elevations = {rawElevations.front(), rawElevations.back()};
                } else {
                    sampled.points     = std::move(rawPoints);
                    sampled.normals    = std::move(rawNormals);
                    sampled.distances  = std::move(rawDistances);
                    sampled.elevations = std::move(rawElevations);
                }
                roads.push_back(std::move(sampled));
            }
            std::sort(roads.begin(), roads.end(), [](const auto &a, const auto &b) { return a.source->id < b.source->id; });
            return true;
        }

        bool CheckRoadCenterlineCrossings(const std::vector<SampledRoad> &roads, Diagnostic &error)
        {
            constexpr double                                                               segCellSize = 32.0;
            std::map<std::pair<int32_t, int32_t>, std::vector<std::pair<size_t, size_t>>> segGrid;
            for (size_t i = 0; i < roads.size(); ++i) {
                const auto &pts = roads[i].points;
                for (size_t a = 1; a < pts.size(); ++a) {
                    const int32_t gx0 = static_cast<int32_t>(std::floor((std::min(pts[a - 1][0], pts[a][0]) - 0.01) / segCellSize));
                    const int32_t gx1 = static_cast<int32_t>(std::floor((std::max(pts[a - 1][0], pts[a][0]) + 0.01) / segCellSize));
                    const int32_t gy0 = static_cast<int32_t>(std::floor((std::min(pts[a - 1][1], pts[a][1]) - 0.01) / segCellSize));
                    const int32_t gy1 = static_cast<int32_t>(std::floor((std::max(pts[a - 1][1], pts[a][1]) + 0.01) / segCellSize));
                    for (int32_t gx = gx0; gx <= gx1; ++gx)
                        for (int32_t gy = gy0; gy <= gy1; ++gy)
                            segGrid[{gx, gy}].push_back({i, a});
                }
            }
            using SegPair = std::array<size_t, 4>;
            std::vector<SegPair> segPairs;
            for (const auto &[cellKey, bucket] : segGrid) {
                for (size_t u = 0; u < bucket.size(); ++u) {
                    for (size_t v = u + 1; v < bucket.size(); ++v) {
                        auto pA = bucket[u], pB = bucket[v];
                        if (pA > pB)
                            std::swap(pA, pB);
                        const size_t i = pA.first, a = pA.second, j = pB.first, b = pB.second;
                        if (i == j && (a == b || a + 1 == b || b + 1 == a))
                            continue;
                        segPairs.push_back({i, a, j, b});
                    }
                }
            }
            std::sort(segPairs.begin(), segPairs.end());
            segPairs.erase(std::unique(segPairs.begin(), segPairs.end()), segPairs.end());
            std::string why;
            for (const auto &sp : segPairs) {
                const size_t i = sp[0], a = sp[1], j = sp[2], b = sp[3];
                const auto  &x = roads[i], &y = roads[j];
                const auto   sharedEnd = [&](bool xStart, bool yStart) {
                    return (xStart ? a == 1 : a == x.points.size() - 1) && (yStart ? b == 1 : b == y.points.size() - 1) &&
                           (xStart ? x.source->start : x.source->end) == (yStart ? y.source->start : y.source->end);
                };
                if (i != j && (sharedEnd(true, true) || sharedEnd(true, false) || sharedEnd(false, true) || sharedEnd(false, false)))
                    continue;
                const Box2 ba{std::min(x.points[a - 1][0], x.points[a][0]), std::max(x.points[a - 1][0], x.points[a][0]),
                              std::min(x.points[a - 1][1], x.points[a][1]), std::max(x.points[a - 1][1], x.points[a][1])};
                const Box2 bb{std::min(y.points[b - 1][0], y.points[b][0]), std::max(y.points[b - 1][0], y.points[b][0]),
                              std::min(y.points[b - 1][1], y.points[b][1]), std::max(y.points[b - 1][1], y.points[b][1])};
                if (!BoxesOverlap(ba, bb))
                    continue;
                // Elevated viaducts/overpasses may cross ground roads when vertical clearance >= 4 m.
                if (x.source->elevated != y.source->elevated || (x.source->elevated && y.source->elevated)) {
                    const double yX = 0.5 * (x.elevations[a - 1] + x.elevations[a]);
                    const double yY = 0.5 * (y.elevations[b - 1] + y.elevations[b]);
                    if (std::abs(yX - yY) >= 4.0)
                        continue;
                }
                bool intersects = false;
                if (!geometry::SegmentsIntersect(x.points[a - 1], x.points[a], y.points[b - 1], y.points[b], kPlanarLimits, intersects, why) ||
                    intersects)
                    return Fail(error, "roads", "crossing", x.source->id, y.source->id,
                                intersects ? "crossing requires an explicit shared node" : why);
            }
            return true;
        }

        bool BuildJunctionsAndRoadSurfaces(const std::map<std::string, const Node *> &nodes,
                                           std::vector<SampledRoad>                  &roads,
                                           std::map<std::string, JunctionData>       &junctions,
                                           Layout                                    &result,
                                           Diagnostic                                &error)
        {
            for (size_t i = 0; i < roads.size(); ++i) {
                junctions[roads[i].source->start].edges.push_back({i, false});
                junctions[roads[i].source->end].edges.push_back({i, true});
            }
            std::string why;
            for (auto &[id, jdata] : junctions) {
                auto &edges = jdata.edges;
                if (edges.empty())
                    return Fail(error, "roads", "degree", id, "edges", "isolated node has no incident roads");
                const auto   nodePos  = nodes.at(id)->position;
                const auto   nodeElev = nodes.at(id)->elevation;
                const size_t deg      = edges.size();

                // Degree-1 cul-de-sac endpoint: rounded turnaround cap.
                if (deg == 1) {
                    const auto  &e    = edges[0];
                    auto        &road = roads[e.road];
                    const auto   u    = Direction(e, roads);
                    const double hW   = road.source->width * 0.5;
                    const double cut  = std::min(hW + 1.0, road.sampler.Length() * 0.45);
                    jdata.cuts        = {cut};
                    road.cut[e.reverse] = cut;

                    Point2 pR{}, pL{};
                    double yR = nodeElev, yL = nodeElev;
                    if (!HalfEdgeOffsetPoint(e, roads, cut, -1.0, pR, yR, why) ||
                        !HalfEdgeOffsetPoint(e, roads, cut, +1.0, pL, yL, why))
                        return Fail(error, "roads", "junction", id, "cul-de-sac", why);

                    Ring                cap;
                    std::vector<double> capElev;
                    PushSnappedUniqueElev(cap, capElev, pR, yR);
                    PushSnappedUniqueElev(cap, capElev, pL, yL);
                    const double baseAngle = std::atan2(Left(u)[1], Left(u)[0]);
                    const double bulbR     = hW * 1.15;
                    for (int k = 1; k <= 4; ++k) {
                        const double theta = baseAngle + (std::numbers::pi * static_cast<double>(k)) / 5.0;
                        const Point2 pt{nodePos[0] + std::cos(theta) * bulbR, nodePos[1] + std::sin(theta) * bulbR};
                        PushSnappedUniqueElev(cap, capElev, pt, nodeElev);
                    }
                    if (!geometry::ValidateRing(cap, kPlanarLimits, false, why))
                        return Fail(error, "roads", "junction", id, "cul-de-sac", why);
                    jdata.polygon          = cap;
                    jdata.vertexElevations = capElev;
                    jdata.box              = MakeBox(cap);
                    result.roadSurfaces.push_back({"junction/" + id, std::move(cap), {}, std::move(capElev)});
                    continue;
                }

                std::sort(edges.begin(), edges.end(), [&](const auto &a, const auto &b) {
                    const auto x = Direction(a, roads), y = Direction(b, roads);
                    return std::atan2(x[1], x[0]) < std::atan2(y[1], y[0]);
                });
                const double minSectorAngle = deg >= 5 ? 0.45 : 0.65;
                jdata.sectors.resize(deg);
                for (size_t i = 0; i < deg; ++i) {
                    const auto  &e    = edges[i];
                    const auto  &next = edges[(i + 1) % deg];
                    const auto   u    = Direction(e, roads);
                    const auto   v    = Direction(next, roads);
                    const auto   ang  = SectorAngle(u, v);
                    if (ang < minSectorAngle)
                        return Fail(error, "roads", "acute", id, "angle", "junction angle is below supported minimum");
                    const double hA  = roads[e.road].source->width * .5;
                    const double hB  = roads[next.road].source->width * .5;
                    const auto   a0  = Add(nodePos, Mul(Left(u), hA));
                    const auto   b0  = Add(nodePos, Mul(Left(v), -hB));
                    auto        &sec = jdata.sectors[i];
                    sec.bridgeElevation = nodeElev;

                    if (ang < std::numbers::pi - 1e-3) {
                        std::vector<OffsetSample> polyA, polyB;
                        if (!BuildHalfEdgeOffsetPoly(e, roads, +1.0, roads[e.road].sampler.Length() * 0.48, polyA, why) ||
                            !BuildHalfEdgeOffsetPoly(next, roads, -1.0, roads[next.road].sampler.Length() * 0.48, polyB, why))
                            return Fail(error, "roads", "junction", id, "offset", why);
                        Point2 hit{};
                        double sA = 0, sB = 0;
                        if (IntersectOffsetPolylines(polyA, polyB, hit, sA, sB)) {
                            sec.sLeft  = sA;
                            sec.sRight = sB;
                            sec.bridge = {SnapPt(hit)};
                            Point2 tmpA{}, tmpB{};
                            double yA = nodeElev, yB = nodeElev;
                            if (HalfEdgeOffsetPoint(e, roads, sA, +1.0, tmpA, yA, why) &&
                                HalfEdgeOffsetPoint(next, roads, sB, -1.0, tmpB, yB, why))
                                sec.bridgeElevation = (yA + yB) * .5;
                        } else {
                            sec.bridge = {SnapPt(a0)};
                            if (SnapPt(b0) != sec.bridge.back())
                                sec.bridge.push_back(SnapPt(b0));
                        }
                    } else if (std::abs(ang - std::numbers::pi) <= 1e-3) {
                        if (Length(Sub(a0, b0)) <= kPlanarLimits.grid * 1.5)
                            sec.bridge = {SnapPt(Mul(Add(a0, b0), 0.5))};
                        else
                            sec.bridge = {SnapPt(a0), SnapPt(b0)};
                    } else {
                        // Reflex sector (> 180 deg): capped outward miter or bevel to prevent spikes and bow-ties.
                        const auto cross = u[0] * v[1] - u[1] * v[0];
                        bool       miter = false;
                        Point2     mPt{};
                        if (std::abs(cross) > 1e-8) {
                            const auto delta = Sub(b0, a0);
                            const auto t     = (delta[0] * v[1] - delta[1] * v[0]) / cross;
                            const auto s     = (delta[0] * u[1] - delta[1] * u[0]) / cross;
                            mPt              = Add(a0, Mul(u, t));
                            if (t < 0 && s < 0 && Length(Sub(mPt, nodePos)) <= 1.55 * std::max(hA, hB))
                                miter = true;
                        }
                        if (miter) {
                            sec.bridge = {SnapPt(mPt)};
                        } else {
                            sec.bridge = {SnapPt(a0)};
                            if (SnapPt(b0) != sec.bridge.back())
                                sec.bridge.push_back(SnapPt(b0));
                        }
                    }
                }
                jdata.cuts.resize(deg);
                for (size_t i = 0; i < deg; ++i) {
                    const auto &e    = edges[i];
                    auto       &road = roads[e.road];
                    const auto  trim = std::max(jdata.sectors[i].sLeft, jdata.sectors[(i + deg - 1) % deg].sRight);
                    const auto  cut  = trim + 1.0;
                    if (cut >= road.sampler.Length() * 0.49)
                        return Fail(error, "roads", "junction-overlap", road.source->id, "length", "junction reservation exceeds half road length");
                    jdata.cuts[i]       = cut;
                    road.cut[e.reverse] = cut;
                }
                Ring                junction;
                std::vector<double> junctionElev;
                for (size_t i = 0; i < deg; ++i) {
                    const auto &e    = edges[i];
                    const auto &next = edges[(i + 1) % deg];
                    const auto &sec  = jdata.sectors[i];
                    Point2      pR{}, pL{};
                    double      yR = nodeElev, yL = nodeElev;
                    if (!HalfEdgeOffsetPoint(e, roads, jdata.cuts[i], -1.0, pR, yR, why) ||
                        !HalfEdgeOffsetPoint(e, roads, jdata.cuts[i], +1.0, pL, yL, why))
                        return Fail(error, "roads", "junction", id, "cut", why);
                    PushSnappedUniqueElev(junction, junctionElev, pR, yR);
                    PushSnappedUniqueElev(junction, junctionElev, pL, yL);
                    AppendHalfEdgeInteriorKnots(e, roads, +1.0, sec.sLeft, jdata.cuts[i], true, junction, junctionElev);
                    if (!roads[e.road].straight && sec.sLeft == 0) {
                        Point2 a0{};
                        double ya0 = nodeElev;
                        if (HalfEdgeOffsetPoint(e, roads, 0.0, +1.0, a0, ya0, why))
                            PushSnappedUniqueElev(junction, junctionElev, a0, ya0);
                    }
                    for (const auto &bp : sec.bridge)
                        PushSnappedUniqueElev(junction, junctionElev, bp, sec.bridgeElevation);
                    if (!roads[next.road].straight && sec.sRight == 0) {
                        Point2 b0{};
                        double yb0 = nodeElev;
                        if (HalfEdgeOffsetPoint(next, roads, 0.0, -1.0, b0, yb0, why))
                            PushSnappedUniqueElev(junction, junctionElev, b0, yb0);
                    }
                    AppendHalfEdgeInteriorKnots(next, roads, -1.0, sec.sRight, jdata.cuts[(i + 1) % deg], false, junction, junctionElev);
                }
                if (junction.size() > 1 && junction.front() == junction.back()) {
                    junction.pop_back();
                    junctionElev.pop_back();
                }
                if (!geometry::SnapRing(junction, kPlanarLimits, junction, why))
                    return Fail(error, "roads", "junction", id, "surface", why);
                jdata.polygon          = junction;
                jdata.vertexElevations = junctionElev;
                jdata.box              = MakeBox(junction);
                result.roadSurfaces.push_back({"junction/" + id, std::move(junction), {}, std::move(junctionElev)});
            }

            std::vector<Ring> roadStripPolys(roads.size());
            std::vector<Box2> roadStripBoxes(roads.size());
            for (size_t r = 0; r < roads.size(); ++r) {
                const auto &road  = roads[r];
                const auto  begin = road.cut[0], end = road.sampler.Length() - road.cut[1];
                if (begin >= end - 0.01)
                    return Fail(error, "roads", "junction-overlap", road.source->id, "length", "junction reservations overlap");
                std::vector<double> cuts{begin};
                if (!road.straight) {
                    for (size_t i = 1; i + 1 < road.distances.size(); ++i) {
                        const auto d = road.distances[i];
                        if (d > begin + 0.15 && d < end - 0.15)
                            cuts.push_back(d);
                    }
                }
                cuts.push_back(end);

                std::vector<StripSlice> slices;
                slices.reserve(cuts.size());
                Ring left, right;
                for (const auto d : cuts) {
                    Point2 p{}, n{};
                    double elev = 0;
                    if (!SampleRoadPoint(road.sampler, d, p, n, elev, why))
                        return Fail(error, "roads", "sampling", road.source->id, "path", why);
                    const auto rPt = SnapPt(Add(p, Mul(n, -road.source->width * .5)));
                    const auto lPt = SnapPt(Add(p, Mul(n, road.source->width * .5)));
                    slices.push_back({rPt, lPt, d, elev});
                    PushSnappedUnique(right, rPt);
                    PushSnappedUnique(left, lPt);
                }
                Ring strip = right;
                for (auto it = left.rbegin(); it != left.rend(); ++it)
                    PushSnappedUnique(strip, *it);
                if (strip.size() > 1 && strip.front() == strip.back())
                    strip.pop_back();
                if (!geometry::SnapRing(strip, kPlanarLimits, strip, why))
                    return Fail(error, "roads", "strip", road.source->id, "surface", why);
                roadStripPolys[r] = strip;
                roadStripBoxes[r] = MakeBox(strip);
                result.roadSurfaces.push_back({"road/" + road.source->id, std::move(strip), std::move(slices)});
            }

            // Spatial-grid accelerated overlap check across carriageways and non-incident junctions.
            struct SurfItem {
                bool        isJunction = false;
                bool        elevated   = false;
                double      meanElev   = 0.0;
                size_t      roadIdx    = 0;
                std::string id;
                const Ring *poly = nullptr;
                Box2        box;
            };
            std::vector<SurfItem> surfItems;
            surfItems.reserve(roads.size() + junctions.size());
            for (size_t i = 0; i < roads.size(); ++i) {
                double sumY = 0.0;
                for (double y : roads[i].elevations)
                    sumY += y;
                const double meanY = roads[i].elevations.empty() ? 0.0 : sumY / static_cast<double>(roads[i].elevations.size());
                surfItems.push_back({false, roads[i].source->elevated, meanY, i, roads[i].source->id, &roadStripPolys[i], roadStripBoxes[i]});
            }
            for (const auto &[jid, jdata] : junctions) {
                const bool jElevated = !jdata.edges.empty() && std::all_of(jdata.edges.begin(), jdata.edges.end(), [&](const HalfEdge &e) {
                    return roads[e.road].source->elevated;
                });
                surfItems.push_back({true, jElevated, nodes.at(jid)->elevation, 0, jid, &jdata.polygon, jdata.box});
            }
            constexpr double                                           surfCellSize = 48.0;
            std::map<std::pair<int32_t, int32_t>, std::vector<size_t>> surfGrid;
            for (size_t idx = 0; idx < surfItems.size(); ++idx) {
                const auto   &b   = surfItems[idx].box;
                const int32_t gx0 = static_cast<int32_t>(std::floor(b.minX / surfCellSize));
                const int32_t gx1 = static_cast<int32_t>(std::floor(b.maxX / surfCellSize));
                const int32_t gy0 = static_cast<int32_t>(std::floor(b.minY / surfCellSize));
                const int32_t gy1 = static_cast<int32_t>(std::floor(b.maxY / surfCellSize));
                for (int32_t gx = gx0; gx <= gx1; ++gx)
                    for (int32_t gy = gy0; gy <= gy1; ++gy)
                        surfGrid[{gx, gy}].push_back(idx);
            }
            std::vector<std::pair<size_t, size_t>> surfPairs;
            for (const auto &[cellKey, bucket] : surfGrid)
                for (size_t u = 0; u < bucket.size(); ++u)
                    for (size_t v = u + 1; v < bucket.size(); ++v)
                        surfPairs.push_back({std::min(bucket[u], bucket[v]), std::max(bucket[u], bucket[v])});
            std::sort(surfPairs.begin(), surfPairs.end());
            surfPairs.erase(std::unique(surfPairs.begin(), surfPairs.end()), surfPairs.end());
            for (const auto &[ia, ib] : surfPairs) {
                const auto &sa = surfItems[ia], &sb = surfItems[ib];
                if (!sa.isJunction && sb.isJunction && (sb.id == roads[sa.roadIdx].source->start || sb.id == roads[sa.roadIdx].source->end))
                    continue;
                if ((sa.elevated || sb.elevated) && std::abs(sa.meanElev - sb.meanElev) >= 4.0)
                    continue;
                bool overlap = false;
                if (!PolygonsOverlap(*sa.poly, sa.box, *sb.poly, sb.box, overlap, why) || overlap) {
                    if (sa.isJunction && sb.isJunction)
                        return Fail(error, "roads", "junction-overlap", sa.id, sb.id, overlap ? "junction surfaces overlap" : why);
                    return Fail(error, "roads", "crossing", sa.id, sb.id,
                                overlap ? (sb.isJunction ? "road carriageway collides with an unrelated junction"
                                                         : "road carriageways overlap without a shared junction")
                                        : why);
                }
            }
            return true;
        }

        bool ExtractAndSubdivideBlocks(const std::vector<SampledRoad>            &roads,
                                       const std::map<std::string, JunctionData> &junctions,
                                       const PlanningProfile                     &profile,
                                       Layout                                    &result,
                                       Diagnostic                                &error)
        {
            std::string                       why;
            std::set<std::pair<size_t, bool>> visited;
            for (size_t r = 0; r < roads.size(); ++r) {
                if (roads[r].source->elevated)
                    continue;
                for (bool reverse : {false, true}) {
                    HalfEdge current{r, reverse};
                    if (visited.contains({r, reverse}))
                        continue;
                    Ring                     boundary;
                    std::vector<HalfEdge>    faceEdges;
                    std::vector<std::string> lineage;
                    while (!visited.contains({current.road, current.reverse})) {
                        visited.insert({current.road, current.reverse});
                        faceEdges.push_back(current);
                        const auto &road = roads[current.road];
                        lineage.push_back(road.source->id);
                        for (size_t k = 0; k + 1 < road.points.size(); ++k)
                            boundary.push_back(road.points[current.reverse ? road.points.size() - 1 - k : k]);
                        const auto &edges    = junctions.at(Destination(current, roads)).edges;
                        const auto  opposite = std::find_if(edges.begin(), edges.end(),
                                                            [&](const auto &e) { return e.road == current.road && e.reverse != current.reverse; });
                        const auto  index    = static_cast<size_t>(opposite - edges.begin());
                        current              = edges[(index + edges.size() - 1) % edges.size()];
                    }
                    if (current.road != r || current.reverse != reverse)
                        return Fail(error, "blocks", "traversal", roads[r].source->id, "face", "half-edge traversal did not close");
                    if (geometry::SignedArea(boundary) <= 0)
                        continue;
                    std::sort(lineage.begin(), lineage.end());
                    CityBlock block;
                    block.id = "block";
                    for (const auto &id : lineage)
                        block.id += "/" + id;
                    if (!geometry::SnapRing(boundary, kPlanarLimits, block.roadBoundary, why) ||
                        !geometry::ValidateRing(block.roadBoundary, kPlanarLimits, false, why))
                        return Fail(error, "blocks", "unsupported-topology", block.id, "boundary", why);

                    // Assemble block.curb directly from the shared snapped junction corners and road offset curves.
                    Ring                      curb;
                    std::vector<double>       curbElev;
                    std::vector<const Road *> curbRoads;
                    for (const auto &h : faceEdges) {
                        const auto &road     = roads[h.road];
                        const auto  len      = road.sampler.Length();
                        const auto &jStart   = junctions.at(Origin(h, roads));
                        const auto &jEnd     = junctions.at(Destination(h, roads));
                        const auto  idxStart = static_cast<size_t>(
                            std::find_if(jStart.edges.begin(), jStart.edges.end(),
                                         [&](const auto &e) { return e.road == h.road && e.reverse == h.reverse; }) -
                            jStart.edges.begin());
                        const auto idxOpp = static_cast<size_t>(
                            std::find_if(jEnd.edges.begin(), jEnd.edges.end(),
                                         [&](const auto &e) { return e.road == h.road && e.reverse != h.reverse; }) -
                            jEnd.edges.begin());
                        const auto &secStart = jStart.sectors[idxStart];
                        const auto &secEnd   = jEnd.sectors[(idxOpp + jEnd.edges.size() - 1) % jEnd.edges.size()];
                        const auto  cutStart = jStart.cuts[idxStart];
                        const auto  cutEnd   = jEnd.cuts[idxOpp];

                        Ring                chain;
                        std::vector<double> chainElev;
                        PushSnappedUniqueElev(chain, chainElev, secStart.bridge.front(), secStart.bridgeElevation);
                        if (!road.straight) {
                            AppendHalfEdgeInteriorKnots(h, roads, +1.0, secStart.sLeft, cutStart, false, chain, chainElev);
                            Point2 pStart{}, pEnd{};
                            double yStart = 0, yEnd = 0;
                            if (!HalfEdgeOffsetPoint(h, roads, cutStart, +1.0, pStart, yStart, why) ||
                                !HalfEdgeOffsetPoint(h, roads, len - cutEnd, +1.0, pEnd, yEnd, why))
                                return Fail(error, "blocks", "inset", block.id, "curb", why);
                            PushSnappedUniqueElev(chain, chainElev, pStart, yStart);
                            AppendHalfEdgeInteriorKnots(h, roads, +1.0, cutStart, len - cutEnd, false, chain, chainElev);
                            PushSnappedUniqueElev(chain, chainElev, pEnd, yEnd);
                            AppendHalfEdgeInteriorKnots(h, roads, +1.0, len - cutEnd, len - secEnd.sRight, false, chain, chainElev);
                        }
                        PushSnappedUniqueElev(chain, chainElev, secEnd.bridge.back(), secEnd.bridgeElevation);

                        // Smooth 1-grid-unit quantization jitter only on continuously convex chains; keep concave/S-curves intact.
                        bool roadConvex = true;
                        if (!road.straight && road.points.size() > 2) {
                            for (size_t i = 1; i + 1 < road.points.size(); ++i) {
                                const auto &a = road.points[h.reverse ? road.points.size() - i : i - 1];
                                const auto &b = road.points[h.reverse ? road.points.size() - 1 - i : i];
                                const auto &c = road.points[h.reverse ? road.points.size() - 2 - i : i + 1];
                                if (Cross2(a, b, c) < -1e-6) {
                                    roadConvex = false;
                                    break;
                                }
                            }
                        }
                        if (roadConvex && chain.size() > 2) {
                            Ring                convexChain;
                            std::vector<double> convexElev;
                            convexChain.reserve(chain.size());
                            convexElev.reserve(chain.size());
                            for (size_t ci = 0; ci < chain.size(); ++ci) {
                                while (convexChain.size() >= 2 && IntCross(convexChain[convexChain.size() - 2], convexChain.back(), chain[ci]) < 0) {
                                    convexChain.pop_back();
                                    convexElev.pop_back();
                                }
                                convexChain.push_back(chain[ci]);
                                convexElev.push_back(chainElev[ci]);
                            }
                            chain     = std::move(convexChain);
                            chainElev = std::move(convexElev);
                        }
                        for (size_t i = 0; i + 1 < chain.size(); ++i) {
                            if (curb.empty() || curb.back() != chain[i]) {
                                curb.push_back(chain[i]);
                                curbElev.push_back(chainElev[i]);
                            }
                            curbRoads.push_back(road.source);
                        }
                        if (secEnd.bridge.size() == 2 && secEnd.bridge.back() != secEnd.bridge.front()) {
                            if (curb.empty() || curb.back() != secEnd.bridge.back()) {
                                curb.push_back(secEnd.bridge.back());
                                curbElev.push_back(secEnd.bridgeElevation);
                            }
                            curbRoads.push_back(road.source);
                        }
                    }
                    if (curb.size() != curbRoads.size() || !geometry::ValidateRing(curb, kPlanarLimits, false, why))
                        return Fail(error, "blocks", "inset", block.id, "curb", why.empty() ? "invalid unified curb ring" : why);
                    block.curb = std::move(curb);
                    if (!SubdivideCityBlock(block, curbRoads, curbElev, profile, result.lots, error))
                        return false;
                    result.blocks.push_back(std::move(block));
                }
            }
            if (result.blocks.empty())
                return Fail(error, "blocks", "empty", "network", "faces", "network contains no supported bounded blocks");
            return true;
        }
    } // namespace

    std::string Diagnostic::Describe() const
    {
        return stage + ":" + code + " [" + entity + "]." + field + ": " + message;
    }

    bool BuildRoadLayout(const Network &network, Layout &output, Diagnostic &error)
    {
        std::map<std::string, const Node *> nodes;
        std::vector<SampledRoad>            roads;
        if (!ValidateAndSampleRoads(network, nodes, roads, error) || !CheckRoadCenterlineCrossings(roads, error))
            return false;

        std::map<std::string, JunctionData> junctions;
        Layout                              result;
        if (!BuildJunctionsAndRoadSurfaces(nodes, roads, junctions, result, error) ||
            !ExtractAndSubdivideBlocks(roads, junctions, network.profile, result, error))
            return false;

        std::sort(result.blocks.begin(), result.blocks.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        std::sort(result.lots.begin(), result.lots.end(), [](const auto &a, const auto &b) { return a.id < b.id; });
        output = std::move(result);
        return true;
    }
} // namespace sky::pcg::city::v2
