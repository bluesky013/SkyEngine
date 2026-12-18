//
// Created on 2026/12/13.
//

#include <core/math/PlanarGeometry.h>

#include "PlanarGeometryInternal.h"

namespace sky::geometry {
    using namespace detail;

    bool InsetConvex(std::span<const Point2> ring, double distance, const PlanarLimits &l, Ring &out, std::string &error)
    {
        if (ring.size() > l.maxVertices || l.maxVertices > 4096)
            return Fail(error, "polygon: invalid vertex count");
        const std::vector<double> distances(ring.size(), distance);
        return InsetConvex(ring, distances, l, out, error);
    }
    bool InsetConvex(std::span<const Point2> ring, std::span<const double> distances, const PlanarLimits &l, Ring &out, std::string &error)
    {
        if (!ValidateRing(ring, l, true, error))
            return false;
        if (distances.size() != ring.size() || std::any_of(distances.begin(), distances.end(), [&](double distance) {
                return !std::isfinite(distance) || distance <= 0 || distance > l.maxCoordinate;
            }))
            return Fail(error, "polygon: invalid inset distance");
        Ring snapped;
        if (!SnapRing(ring, l, snapped, error))
            return false;
        Ring result;
        for (size_t i = 0; i < snapped.size(); ++i) {
            const auto &a = snapped[(i + snapped.size() - 1) % snapped.size()], &b = snapped[i], &c = snapped[(i + 1) % snapped.size()];
            Point2      u{b[0] - a[0], b[1] - a[1]}, v{c[0] - b[0], c[1] - b[1]};
            const auto  ul = std::hypot(u[0], u[1]), vl = std::hypot(v[0], v[1]);
            u                     = {u[0] / ul, u[1] / ul};
            v                     = {v[0] / vl, v[1] / vl};
            const auto   previous = distances[(i + distances.size() - 1) % distances.size()], distance = distances[i];
            const Point2 x{b[0] - u[1] * previous, b[1] + u[0] * previous}, y{b[0] - v[1] * distance, b[1] + v[0] * distance};
            const auto   cross = u[0] * v[1] - u[1] * v[0];
            if (std::abs(cross) <= 1e-10 && std::abs(previous - distance) > l.grid * .5)
                return Fail(error, "polygon: collinear edges require matching inset distances");
            Point2 p = y;
            if (std::abs(cross) > 1e-10) {
                const auto t = ((y[0] - x[0]) * v[1] - (y[1] - x[1]) * v[0]) / cross;
                p            = {x[0] + u[0] * t, x[1] + u[1] * t};
            }
            result.push_back(p);
        }
        Ring candidate;
        if (!SnapRing(result, l, candidate, error) || !ValidateRing(candidate, l, true, error))
            return false;
        for (size_t i = 0; i < snapped.size(); ++i) {
            const auto &a = snapped[i], &b = snapped[(i + 1) % snapped.size()];
            const auto  length = std::hypot(b[0] - a[0], b[1] - a[1]);
            const auto &x = candidate[i], &y = candidate[(i + 1) % candidate.size()];
            if ((b[0] - a[0]) * (y[0] - x[0]) + (b[1] - a[1]) * (y[1] - x[1]) <= 0)
                return Fail(error, "polygon: inset changed edge topology");
            for (const auto &p : candidate)
                if (Cross(a, b, p) / length < distances[i] - l.grid * 1.5)
                    return Fail(error, "polygon: inset collapsed");
        }
        out = std::move(candidate);
        return true;
    }
    bool ClipInsetConvex(std::span<const Point2> ring,
                         std::span<const double> distances,
                         const PlanarLimits     &l,
                         Ring                   &out,
                         std::vector<uint32_t>  &sourceEdges,
                         std::string            &error)
    {
        if (!ValidateRing(ring, l, true, error))
            return false;
        if (distances.size() != ring.size() ||
            std::any_of(distances.begin(), distances.end(), [&](double d) { return !std::isfinite(d) || d <= 0 || d > l.maxCoordinate; }))
            return Fail(error, "polygon: invalid inset distances");
        struct ClipVertex {
            Point2   point{};
            uint32_t owner = 0;
        };
        std::vector<ClipVertex> poly;
        poly.reserve(ring.size());
        for (uint32_t i = 0; i < ring.size(); ++i)
            poly.push_back({ring[i], i});
        for (uint32_t i = 0; i < ring.size(); ++i) {
            const auto             &a      = ring[i], &b = ring[(i + 1) % ring.size()];
            const auto              offset = distances[i] * std::hypot(b[0] - a[0], b[1] - a[1]);
            std::vector<ClipVertex> next;
            for (size_t j = 0; j < poly.size(); ++j) {
                const auto &x = poly[j], &y = poly[(j + 1) % poly.size()];
                const auto  dx = Cross(a, b, x.point) - offset, dy = Cross(a, b, y.point) - offset;
                if (dx > 0) {
                    next.push_back(x);
                    if (dy < 0) {
                        const auto t = dx / (dx - dy);
                        next.push_back({{x.point[0] + (y.point[0] - x.point[0]) * t, x.point[1] + (y.point[1] - x.point[1]) * t}, i});
                    }
                } else if (dx == 0) {
                    next.push_back({x.point, dy < 0 ? i : x.owner});
                } else if (dy > 0) {
                    const auto t = dx / (dx - dy);
                    next.push_back({{x.point[0] + (y.point[0] - x.point[0]) * t, x.point[1] + (y.point[1] - x.point[1]) * t}, x.owner});
                }
            }
            if (next.size() < 3)
                return Fail(error, "polygon: inset collapsed");
            if (next.size() > l.maxVertices)
                return Fail(error, "polygon: inset capacity exceeded");
            poly = std::move(next);
        }
        Ring                  clean;
        std::vector<uint32_t> lineage;
        for (const auto &v : poly) {
            IntPoint q{};
            if (!Convert(v.point, l, q, error))
                return false;
            const Point2 snapped{q[0] * l.grid, q[1] * l.grid};
            if (!clean.empty() && clean.back() == snapped) {
                lineage.back() = v.owner;
            } else {
                clean.push_back(snapped);
                lineage.push_back(v.owner);
            }
        }
        if (clean.size() > 1 && clean.front() == clean.back()) {
            clean.pop_back();
            lineage.pop_back();
        }
        // Snap-rounding a continuous half-plane intersection can push a sliver vertex <= 0.5*grid inward.
        bool repaired = true;
        while (repaired && clean.size() > 3) {
            repaired       = false;
            const size_t n = clean.size();
            for (size_t i = 0; i < n; ++i) {
                const size_t prev = (i + n - 1) % n, next = (i + 1) % n;
                IntPoint     a{}, b{}, c{};
                if (!Convert(clean[prev], l, a, error) || !Convert(clean[i], l, b, error) || !Convert(clean[next], l, c, error))
                    return false;
                if (Cross(a, b, c) < 0) {
                    const Point2 mid{(clean[prev][0] + clean[next][0]) * .5, (clean[prev][1] + clean[next][1]) * .5};
                    const auto   residual = [&](uint32_t owner) {
                        const auto &p = ring[owner], &q = ring[(owner + 1) % ring.size()];
                        return std::abs(Cross(p, q, mid) / std::hypot(q[0] - p[0], q[1] - p[1]) - distances[owner]);
                    };
                    if (residual(lineage[i]) < residual(lineage[prev]))
                        lineage[prev] = lineage[i];
                    clean.erase(clean.begin() + static_cast<ptrdiff_t>(i));
                    lineage.erase(lineage.begin() + static_cast<ptrdiff_t>(i));
                    repaired = true;
                    break;
                }
            }
        }
        if (!ValidateRing(clean, l, true, error))
            return false;
        for (size_t j = 0; j < clean.size(); ++j) {
            const auto  &x = clean[j], &y = clean[(j + 1) % clean.size()];
            const Point2 middle{(x[0] + y[0]) * .5, (x[1] + y[1]) * .5};
            const auto   owner = lineage[j];
            for (uint32_t i = 0; i < ring.size(); ++i) {
                const auto &a        = ring[i], &b = ring[(i + 1) % ring.size()];
                const auto  distance = Cross(a, b, middle) / std::hypot(b[0] - a[0], b[1] - a[1]) - distances[i];
                if (distance < -l.grid * 1.5)
                    return Fail(error, "polygon: inset precision contract exceeded");
                if (i == owner && std::abs(distance) > l.grid * 1.5)
                    return Fail(error, "polygon: inset boundary correspondence lost");
            }
        }
        out         = std::move(clean);
        sourceEdges = std::move(lineage);
        return true;
    }
    bool InsetSimple(std::span<const Point2>  ring,
                     std::span<const double>  distances,
                     const PlanarLimits      &l,
                     std::vector<OffsetLoop> &outputs,
                     std::string             &error)
    {
        if (!ValidateRing(ring, l, false, error))
            return false;
        if (distances.size() != ring.size() ||
            std::any_of(distances.begin(), distances.end(), [&](double d) { return !std::isfinite(d) || d <= 0 || d > l.maxCoordinate; }))
            return Fail(error, "polygon: invalid inset distances");
        Ring snapped;
        if (!SnapRing(ring, l, snapped, error))
            return false;

        struct WaveEdge {
            Point2   u{};
            Point2   n{};
            double   speed = 0;
            uint32_t owner = 0;
        };
        struct WaveVertex {
            Point2   p{};
            Point2   w{};
            WaveEdge out;
            bool     reflex = false;
        };
        using WaveLoop = std::vector<WaveVertex>;

        WaveLoop initial;
        initial.reserve(snapped.size());
        for (uint32_t i = 0; i < snapped.size(); ++i) {
            const auto  &a   = snapped[i], &b = snapped[(i + 1) % snapped.size()];
            const auto   dx  = b[0] - a[0], dy = b[1] - a[1];
            const auto   len = std::hypot(dx, dy);
            const Point2 u{dx / len, dy / len};
            const Point2 n{-u[1], u[0]};
            initial.push_back({a, {}, {u, n, distances[i], i}, false});
        }
        std::vector<WaveLoop> loops;
        loops.push_back(std::move(initial));

        const auto loopArea = [](const WaveLoop &loop) {
            if (loop.size() < 3)
                return 0.0;
            const auto &o = loop[0].p;
            double      a = 0;
            for (size_t i = 1; i + 1 < loop.size(); ++i)
                a += (loop[i].p[0] - o[0]) * (loop[i + 1].p[1] - o[1]) - (loop[i].p[1] - o[1]) * (loop[i + 1].p[0] - o[0]);
            return a * .5;
        };

        const auto cleanLoops = [&](std::vector<WaveLoop> &active) {
            bool changed = true;
            while (changed) {
                changed = false;
                for (size_t li = 0; li < active.size();) {
                    auto &loop = active[li];
                    if (loop.size() < 3) {
                        active.erase(active.begin() + static_cast<ptrdiff_t>(li));
                        changed = true;
                        continue;
                    }
                    bool         loopEdited = false;
                    const size_t n          = loop.size();
                    for (size_t i = 0; i < n; ++i) {
                        const size_t next = (i + 1) % n;
                        const double dx   = loop[next].p[0] - loop[i].p[0];
                        const double dy   = loop[next].p[1] - loop[i].p[1];
                        const double proj = dx * loop[i].out.u[0] + dy * loop[i].out.u[1];
                        if (std::hypot(dx, dy) <= 1e-7 || proj <= 1e-7) {
                            loop[next].p = {(loop[i].p[0] + loop[next].p[0]) * .5, (loop[i].p[1] + loop[next].p[1]) * .5};
                            loop.erase(loop.begin() + static_cast<ptrdiff_t>(i));
                            loopEdited = true;
                            changed    = true;
                            break;
                        }
                    }
                    if (loopEdited)
                        continue;
                    // Collapse zero-width anti-parallel needles created when a thin arm pinches out.
                    for (size_t i = 0; i < n; ++i) {
                        const size_t prev = (i + n - 1) % n, next = (i + 1) % n;
                        const auto  &up  = loop[prev].out.u, &uc = loop[i].out.u;
                        const double det = up[0] * uc[1] - up[1] * uc[0];
                        const double dot = up[0] * uc[0] + up[1] * uc[1];
                        if (std::abs(det) <= 1e-7 && dot < -1.0 + 1e-7) {
                            const double lp = (loop[i].p[0] - loop[prev].p[0]) * up[0] + (loop[i].p[1] - loop[prev].p[1]) * up[1];
                            const double lc = (loop[next].p[0] - loop[i].p[0]) * uc[0] + (loop[next].p[1] - loop[i].p[1]) * uc[1];
                            if (lp <= lc) {
                                loop[i].p = loop[prev].p;
                                loop.erase(loop.begin() + static_cast<ptrdiff_t>(prev));
                            } else {
                                loop.erase(loop.begin() + static_cast<ptrdiff_t>(i));
                            }
                            loopEdited = true;
                            changed    = true;
                            break;
                        }
                    }
                    if (loopEdited)
                        continue;
                    if (loop.size() == 3 && loopArea(loop) <= 1e-12) {
                        active.erase(active.begin() + static_cast<ptrdiff_t>(li));
                        changed = true;
                        continue;
                    }
                    ++li;
                }
            }
        };

        const auto pointInShiftedLoops = [](const std::vector<WaveLoop> &active, double dt, const Point2 &pt) {
            bool inside = false;
            for (const auto &loop : active) {
                const size_t n = loop.size();
                for (size_t i = 0; i < n; ++i) {
                    const auto  &va = loop[i], &vb = loop[(i + 1) % n];
                    const Point2 a{va.p[0] + dt * va.w[0], va.p[1] + dt * va.w[1]};
                    const Point2 b{vb.p[0] + dt * vb.w[0], vb.p[1] + dt * vb.w[1]};
                    if ((a[1] > pt[1]) != (b[1] > pt[1])) {
                        const double side = Cross(a, b, pt);
                        if ((b[1] > a[1] && side > 0) || (b[1] < a[1] && side < 0))
                            inside = !inside;
                    }
                }
            }
            return inside;
        };

        const size_t maxSteps = std::max<size_t>(snapped.size() * 8, 256);
        double       t        = 0.0;
        for (size_t step = 0; step < maxSteps && t < 1.0 - 1e-12; ++step) {
            cleanLoops(loops);
            if (loops.empty())
                break;

            for (auto &loop : loops) {
                const size_t n = loop.size();
                for (size_t i = 0; i < n; ++i) {
                    const auto  &pe  = loop[(i + n - 1) % n].out;
                    const auto  &ne  = loop[i].out;
                    const double det = pe.u[0] * ne.u[1] - pe.u[1] * ne.u[0];
                    const double dot = pe.u[0] * ne.u[0] + pe.u[1] * ne.u[1];
                    if (std::abs(det) > 1e-9) {
                        loop[i].w      = {(pe.speed * ne.n[1] - ne.speed * pe.n[1]) / det, (pe.n[0] * ne.speed - ne.n[0] * pe.speed) / det};
                        loop[i].reflex = det < 0;
                    } else if (dot > 0) {
                        if (std::abs(pe.speed - ne.speed) > l.grid * .5)
                            return Fail(error, "polygon: collinear edges require matching inset distances");
                        loop[i].w      = {pe.n[0] * pe.speed, pe.n[1] * pe.speed};
                        loop[i].reflex = false;
                    } else {
                        return Fail(error, "polygon: singular wavefront vertex");
                    }
                }
            }

            const double remaining = 1.0 - t;
            enum class EventKind { NONE, EDGE, SPLIT };
            EventKind bestKind = EventKind::NONE;
            double    bestDt   = remaining + 1.0;
            size_t    bestLi = 0, bestEi = 0, bestLj = 0, bestEj = 0;

            for (size_t li = 0; li < loops.size(); ++li) {
                const auto  &loop = loops[li];
                const size_t n    = loop.size();
                for (size_t ei = 0; ei < n; ++ei) {
                    const auto  &a    = loop[ei], &b = loop[(ei + 1) % n];
                    const double len0 = (b.p[0] - a.p[0]) * a.out.u[0] + (b.p[1] - a.p[1]) * a.out.u[1];
                    const double rate = (b.w[0] - a.w[0]) * a.out.u[0] + (b.w[1] - a.w[1]) * a.out.u[1];
                    double       dt   = -1.0;
                    if (len0 <= 1e-8)
                        dt = 0.0;
                    else if (rate < -1e-12)
                        dt = -len0 / rate;
                    if (dt >= 0.0 && dt <= remaining + 1e-12 && dt < bestDt) {
                        bestKind = EventKind::EDGE;
                        bestDt   = dt;
                        bestLi   = li;
                        bestEi   = ei;
                    }
                }
            }

            for (size_t li = 0; li < loops.size(); ++li) {
                const auto  &loopI = loops[li];
                const size_t nI    = loopI.size();
                for (size_t vi = 0; vi < nI; ++vi) {
                    if (!loopI[vi].reflex)
                        continue;
                    const auto &v = loopI[vi];
                    for (size_t lj = 0; lj < loops.size(); ++lj) {
                        const auto  &loopJ = loops[lj];
                        const size_t nJ    = loopJ.size();
                        for (size_t ej = 0; ej < nJ; ++ej) {
                            if (li == lj && (ej == vi || ej == (vi + nI - 1) % nI))
                                continue;
                            const auto  &a     = loopJ[ej], &b = loopJ[(ej + 1) % nJ];
                            const auto  &e     = a.out;
                            const double h0    = e.n[0] * (v.p[0] - a.p[0]) + e.n[1] * (v.p[1] - a.p[1]);
                            const double hRate = e.n[0] * v.w[0] + e.n[1] * v.w[1] - e.speed;
                            if (h0 < -1e-7 || hRate >= -1e-12)
                                continue;
                            const double dt = std::max(0.0, -h0 / hRate);
                            // Prefer edge collapses on near-ties so adjacent shrinkages resolve before splits.
                            if (dt > remaining + 1e-12 || dt >= bestDt - (bestKind == EventKind::EDGE ? 1e-7 : 0.0))
                                continue;
                            const Point2 pV{v.p[0] + dt * v.w[0], v.p[1] + dt * v.w[1]};
                            const Point2 pA{a.p[0] + dt * a.w[0], a.p[1] + dt * a.w[1]};
                            const Point2 pB{b.p[0] + dt * b.w[0], b.p[1] + dt * b.w[1]};
                            const double sA = e.u[0] * pA[0] + e.u[1] * pA[1];
                            const double sB = e.u[0] * pB[0] + e.u[1] * pB[1];
                            const double sV = e.u[0] * pV[0] + e.u[1] * pV[1];
                            if (sB < sA - 1e-7 || sV < sA - 1e-6 || sV > sB + 1e-6)
                                continue;
                            if (dt > 1e-6) {
                                const double probeDt = dt * 0.99;
                                const Point2 probe{v.p[0] + probeDt * v.w[0], v.p[1] + probeDt * v.w[1]};
                                if (!pointInShiftedLoops(loops, probeDt, probe))
                                    continue;
                            }
                            bestKind = EventKind::SPLIT;
                            bestDt   = dt;
                            bestLi   = li;
                            bestEi   = vi;
                            bestLj   = lj;
                            bestEj   = ej;
                        }
                    }
                }
            }

            const double advance = bestKind == EventKind::NONE ? remaining : std::min(bestDt, remaining);
            for (auto &loop : loops)
                for (auto &v : loop) {
                    v.p[0] += advance * v.w[0];
                    v.p[1] += advance * v.w[1];
                }
            t += advance;
            if (bestKind == EventKind::NONE || t >= 1.0 - 1e-12)
                break;

            if (bestKind == EventKind::EDGE) {
                auto        &loop = loops[bestLi];
                const size_t next = (bestEi + 1) % loop.size();
                loop[next].p      = {(loop[bestEi].p[0] + loop[next].p[0]) * .5, (loop[bestEi].p[1] + loop[next].p[1]) * .5};
                loop.erase(loop.begin() + static_cast<ptrdiff_t>(bestEi));
            } else if (bestLi == bestLj) {
                const auto   src  = std::move(loops[bestLi]);
                const size_t n    = src.size();
                const auto   hitP = src[bestEi].p;
                WaveLoop     loopA, loopB;
                loopA.push_back({hitP, {}, src[bestEj].out, false});
                for (size_t k = (bestEj + 1) % n; k != bestEi; k = (k + 1) % n)
                    loopA.push_back(src[k]);
                loopB.push_back({hitP, {}, src[bestEi].out, false});
                for (size_t k = (bestEi + 1) % n;; k = (k + 1) % n) {
                    loopB.push_back(src[k]);
                    if (k == bestEj)
                        break;
                }
                loops[bestLi] = std::move(loopA);
                loops.push_back(std::move(loopB));
            } else {
                const auto   srcI = loops[bestLi], srcJ = loops[bestLj];
                const size_t nI = srcI.size(), nJ = srcJ.size();
                const auto   hitP = srcI[bestEi].p;
                WaveLoop     merged;
                merged.push_back({hitP, {}, srcJ[bestEj].out, false});
                for (size_t stepJ = 1; stepJ <= nJ; ++stepJ)
                    merged.push_back(srcJ[(bestEj + stepJ) % nJ]);
                merged.push_back({hitP, {}, srcI[bestEi].out, false});
                for (size_t stepI = 1; stepI < nI; ++stepI)
                    merged.push_back(srcI[(bestEi + stepI) % nI]);
                const size_t keep = std::min(bestLi, bestLj), drop = std::max(bestLi, bestLj);
                loops[keep] = std::move(merged);
                loops.erase(loops.begin() + static_cast<ptrdiff_t>(drop));
            }
            if (loops.size() > 64)
                return Fail(error, "polygon: inset split capacity exceeded");
        }
        if (t < 1.0 - 1e-9 && !loops.empty())
            return Fail(error, "polygon: straight skeleton step limit exceeded");

        cleanLoops(loops);
        std::vector<OffsetLoop> result;
        for (const auto &loop : loops) {
            if (loop.size() < 3 || loopArea(loop) <= l.grid * l.grid * .25)
                continue;
            Ring                  clean;
            std::vector<uint32_t> lineage;
            for (const auto &v : loop) {
                IntPoint q{};
                if (!Convert(v.p, l, q, error))
                    return false;
                const Point2 sp{q[0] * l.grid, q[1] * l.grid};
                if (!clean.empty() && clean.back() == sp) {
                    lineage.back() = v.out.owner;
                } else {
                    clean.push_back(sp);
                    lineage.push_back(v.out.owner);
                }
            }
            if (clean.size() > 1 && clean.front() == clean.back()) {
                clean.pop_back();
                lineage.pop_back();
            }
            if (!StripReversingSpikes(clean, &lineage, l, error))
                return false;
            if (clean.size() < 3 || SignedArea(clean) <= l.grid * l.grid * .25)
                continue;
            if (!ValidateRing(clean, l, false, error))
                return false;
            for (size_t j = 0; j < clean.size(); ++j) {
                const auto  &x = clean[j], &y = clean[(j + 1) % clean.size()];
                const Point2 mid{(x[0] + y[0]) * .5, (x[1] + y[1]) * .5};
                const auto   owner = lineage[j];
                const auto  &a     = snapped[owner], &b = snapped[(owner + 1) % snapped.size()];
                const auto   dist  = Cross(a, b, mid) / std::hypot(b[0] - a[0], b[1] - a[1]) - distances[owner];
                if (std::abs(dist) > l.grid * 2.0)
                    return Fail(error, "polygon: inset boundary correspondence lost");
            }
            for (const auto &pt : clean) {
                bool inside = false;
                if (!Contains(snapped, pt, l, inside, error) || !inside)
                    return Fail(error, "polygon: inset vertex escaped input boundary");
            }
            result.push_back({std::move(clean), std::move(lineage)});
        }
        if (result.empty())
            return Fail(error, "polygon: inset collapsed");
        outputs = std::move(result);
        return true;
    }
} // namespace sky::geometry
