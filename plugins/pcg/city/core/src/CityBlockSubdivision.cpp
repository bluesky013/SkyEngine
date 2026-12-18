//
// Created on 2026/12/13.
//

#include "CityLayoutInternal.h"

#include <map>

namespace sky::pcg::city::v2::detail {
    namespace {
        struct PolylineCursor {
            Ring                pts;
            std::vector<double> cum;
            double              Total() const { return cum.empty() ? 0.0 : cum.back(); }
        };
        PolylineCursor MakeCursor(Ring pts)
        {
            PolylineCursor c;
            c.pts = std::move(pts);
            c.cum.push_back(0.0);
            for (size_t i = 0; i + 1 < c.pts.size(); ++i)
                c.cum.push_back(c.cum.back() + Length(Sub(c.pts[i + 1], c.pts[i])));
            return c;
        }
        void EvalPolyline(const PolylineCursor &c, double dist, Point2 &pos, Point2 &inwardNormal)
        {
            const auto total = c.Total();
            dist             = std::clamp(dist, 0.0, total);
            const auto it    = std::upper_bound(c.cum.begin(), c.cum.end(), dist);
            const auto idx   = std::min(c.pts.size() - 2, static_cast<size_t>(std::max<ptrdiff_t>(0, it - c.cum.begin() - 1)));
            const auto span  = c.cum[idx + 1] - c.cum[idx];
            const auto t     = span > 1e-12 ? (dist - c.cum[idx]) / span : 0.0;
            pos              = Lerp(c.pts[idx], c.pts[idx + 1], t);
            auto dir         = Sub(c.pts[idx + 1], c.pts[idx]);
            auto dl          = Length(dir);
            dir              = dl > 1e-12 ? Mul(dir, 1.0 / dl) : Point2{1, 0};
            // Smooth normal at polyline vertices to avoid ray discontinuities along curved frontages.
            if (t < 1e-6 && idx > 0) {
                auto prev = Sub(c.pts[idx], c.pts[idx - 1]);
                auto pl   = Length(prev);
                if (pl > 1e-12) {
                    dir = Add(dir, Mul(prev, 1.0 / pl));
                    dl  = Length(dir);
                    if (dl > 1e-12)
                        dir = Mul(dir, 1.0 / dl);
                }
            } else if (t > 1.0 - 1e-6 && idx + 2 < c.pts.size()) {
                auto next = Sub(c.pts[idx + 2], c.pts[idx + 1]);
                auto nl   = Length(next);
                if (nl > 1e-12) {
                    dir = Add(dir, Mul(next, 1.0 / nl));
                    dl  = Length(dir);
                    if (dl > 1e-12)
                        dir = Mul(dir, 1.0 / dl);
                }
            }
            inwardNormal = Left(dir);
        }
        bool CastRayToPolyline(Point2 origin, Point2 dir, const PolylineCursor &target, Point2 &hit, double &tau)
        {
            bool   found   = false;
            double nearest = 1e18;
            for (size_t i = 0; i + 1 < target.pts.size(); ++i) {
                const auto a = Sub(target.pts[i], origin);
                const auto e = Sub(target.pts[i + 1], target.pts[i]);
                const auto d = dir[0] * e[1] - dir[1] * e[0];
                if (std::abs(d) <= 1e-12)
                    continue;
                const auto lam = (a[0] * e[1] - a[1] * e[0]) / d;
                const auto s   = (a[0] * dir[1] - a[1] * dir[0]) / d;
                if (lam > 1e-6 && lam < nearest && s >= -1e-9 && s <= 1.0 + 1e-9) {
                    const auto cs = std::clamp(s, 0.0, 1.0);
                    found         = true;
                    nearest       = lam;
                    hit           = Lerp(target.pts[i], target.pts[i + 1], cs);
                    tau           = target.cum[i] + (target.cum[i + 1] - target.cum[i]) * cs;
                }
            }
            return found;
        }
        struct ChainRun {
            const Road *road      = nullptr;
            size_t      startEdge = 0;
            size_t      edgeCount = 0;
            Ring        vertices;
        };
        bool ExtractRoadChains(const Ring &ring, const std::vector<const Road *> &edgeRoads, std::vector<ChainRun> &chains)
        {
            chains.clear();
            const size_t n = ring.size();
            if (n < 3 || edgeRoads.size() != n)
                return false;
            std::vector<size_t> corners;
            for (size_t i = 0; i < n; ++i)
                if (edgeRoads[i] != edgeRoads[(i + n - 1) % n])
                    corners.push_back(i);
            if (corners.size() < 2)
                return false;
            for (size_t k = 0; k < corners.size(); ++k) {
                const auto s     = corners[k];
                const auto next  = corners[(k + 1) % corners.size()];
                const auto count = (next + n - s) % n;
                ChainRun   run;
                run.road      = edgeRoads[s];
                run.startEdge = s;
                run.edgeCount = count;
                run.vertices.reserve(count + 1);
                for (size_t j = 0; j <= count; ++j)
                    run.vertices.push_back(ring[(s + j) % n]);
                chains.push_back(std::move(run));
            }
            return true;
        }
        bool InsetSingleLoop(const Ring                &curb,
                             bool                       curbConvex,
                             const std::vector<double> &offsets,
                             const std::string         &blockId,
                             const char                *field,
                             const char                *splitMessage,
                             Ring                      &outRing,
                             std::vector<uint32_t>     &outOwners,
                             Diagnostic                &error)
        {
            std::string why;
            if (curbConvex) {
                if (!geometry::ClipInsetConvex(curb, offsets, kPlanarLimits, outRing, outOwners, why))
                    return Fail(error, "blocks", "inset", blockId, field, why);
                return true;
            }
            std::vector<geometry::OffsetLoop> loops;
            if (!geometry::InsetSimple(curb, offsets, kPlanarLimits, loops, why) || loops.size() != 1)
                return Fail(error, "blocks", "inset", blockId, field, loops.size() > 1 ? splitMessage : why);
            outRing   = std::move(loops[0].ring);
            outOwners = std::move(loops[0].sourceEdges);
            return true;
        }
        bool BuildSidewalkStrips(CityBlock                       &block,
                                 const std::vector<const Road *> &curbRoads,
                                 const std::vector<uint32_t>     &buildOwners,
                                 std::vector<const Road *>       &buildRoads,
                                 std::vector<ChainRun>           &curbChains,
                                 std::vector<ChainRun>           &buildChains,
                                 Diagnostic                      &error)
        {
            buildRoads.resize(buildOwners.size());
            for (size_t i = 0; i < buildOwners.size(); ++i)
                buildRoads[i] = curbRoads[buildOwners[i]];
            if (!ExtractRoadChains(block.curb, curbRoads, curbChains) || !ExtractRoadChains(block.buildable, buildRoads, buildChains) ||
                curbChains.size() != buildChains.size())
                return Fail(error, "blocks", "inset", block.id, "sidewalk", "sidewalk inset changed road frontage topology");

            const size_t m          = curbChains.size();
            size_t       buildShift = m;
            for (size_t s = 0; s < m; ++s) {
                bool match = true;
                for (size_t k = 0; k < m; ++k)
                    if (buildChains[(s + k) % m].road != curbChains[k].road) {
                        match = false;
                        break;
                    }
                if (match) {
                    buildShift = s;
                    break;
                }
            }
            if (buildShift == m)
                return Fail(error, "blocks", "inset", block.id, "sidewalk", "sidewalk inset broke road frontage order");
            std::rotate(buildChains.begin(), buildChains.begin() + static_cast<ptrdiff_t>(buildShift), buildChains.end());

            const size_t curbEdgeCount  = block.curb.size();
            const size_t buildEdgeCount = block.buildable.size();
            block.sidewalks.clear();
            block.sidewalks.reserve(m);
            for (size_t k = 0; k < m; ++k) {
                const auto         &cc = curbChains[k];
                const auto         &bc = buildChains[k];
                std::vector<size_t> localOwners(bc.edgeCount);
                for (size_t j = 0; j < bc.edgeCount; ++j) {
                    const auto globalBuildEdge = (bc.startEdge + j) % buildEdgeCount;
                    const auto globalCurbEdge  = buildOwners[globalBuildEdge];
                    localOwners[j]             = (globalCurbEdge + curbEdgeCount - cc.startEdge) % curbEdgeCount;
                }
                SidewalkStrip strip;
                strip.curb = cc.vertices;
                strip.buildable.reserve(cc.vertices.size());
                strip.distances.reserve(cc.vertices.size());
                double accum = 0.0;
                for (size_t r = 0; r < cc.vertices.size(); ++r) {
                    if (r > 0)
                        accum += Length(Sub(cc.vertices[r], cc.vertices[r - 1]));
                    strip.distances.push_back(accum);
                    if (r == 0) {
                        strip.buildable.push_back(bc.vertices.front());
                    } else if (r + 1 == cc.vertices.size()) {
                        strip.buildable.push_back(bc.vertices.back());
                    } else {
                        const auto it = std::lower_bound(localOwners.begin(), localOwners.end(), r);
                        const auto j  = static_cast<size_t>(it - localOwners.begin());
                        strip.buildable.push_back(bc.vertices[std::min(j, bc.vertices.size() - 1)]);
                    }
                }
                std::string why;
                for (size_t r = 0; r + 1 < strip.curb.size(); ++r) {
                    const auto &a = strip.curb[r], &b = strip.curb[r + 1];
                    const auto &c = strip.buildable[r + 1], &d = strip.buildable[r];
                    const Ring  cell = c == d ? Ring{a, b, d} : Ring{a, b, c, d};
                    if (!geometry::ValidateRing(cell, kPlanarLimits, true, why))
                        return Fail(error, "blocks", "correspondence", block.id, "sidewalk", why);
                }
                block.sidewalks.push_back(std::move(strip));
            }
            return true;
        }
        bool SubdivideBlockPerimeter(const CityBlock             &block,
                                     const std::vector<ChainRun> &curbChains,
                                     const std::vector<ChainRun> &buildChains,
                                     const std::vector<uint32_t> &courtOwners,
                                     const PlanningProfile       &profile,
                                     std::vector<Lot>            &lots,
                                     Diagnostic                  &error)
        {
            const size_t        m             = curbChains.size();
            const size_t        curbEdgeCount = block.curb.size();
            const size_t        courtN        = block.courtyard.size();
            std::vector<size_t> curbEdgeToChain(curbEdgeCount, 0);
            for (size_t k = 0; k < m; ++k)
                for (size_t j = 0; j < curbChains[k].edgeCount; ++j)
                    curbEdgeToChain[(curbChains[k].startEdge + j) % curbEdgeCount] = k;

            std::vector<Ring>   courtChains(m);
            std::vector<bool>   hasCourtChain(m, false);
            std::vector<size_t> courtEdgeChain(courtN);
            for (size_t j = 0; j < courtN; ++j)
                courtEdgeChain[j] = curbEdgeToChain[courtOwners[j]];
            std::vector<size_t> courtTransitions;
            for (size_t j = 0; j < courtN; ++j)
                if (courtEdgeChain[j] != courtEdgeChain[(j + courtN - 1) % courtN])
                    courtTransitions.push_back(j);
            if (courtTransitions.size() < 2)
                return Fail(error, "blocks", "inset", block.id, "courtyard", "courtyard lost distinct road correspondence");
            for (size_t t = 0; t < courtTransitions.size(); ++t) {
                const auto s     = courtTransitions[t];
                const auto next  = courtTransitions[(t + 1) % courtTransitions.size()];
                const auto count = (next + courtN - s) % courtN;
                const auto chain = courtEdgeChain[s];
                if (hasCourtChain[chain])
                    return Fail(error, "blocks", "inset", block.id, "courtyard", "non-contiguous courtyard frontage lineage");
                hasCourtChain[chain] = true;
                courtChains[chain].reserve(count + 1);
                for (size_t j = 0; j <= count; ++j)
                    courtChains[chain].push_back(block.courtyard[(s + j) % courtN]);
            }
            for (size_t k = 0; k < m; ++k) {
                if (!hasCourtChain[k]) {
                    size_t nextAlive = (k + 1) % m;
                    while (!hasCourtChain[nextAlive])
                        nextAlive = (nextAlive + 1) % m;
                    courtChains[k] = {courtChains[nextAlive].front()};
                }
            }

            struct StripSliceData {
                PolylineCursor      outer;
                PolylineCursor      inner;
                double              miterStartLen = 0;
                double              miterEndLen   = 0;
                double              blockOffset   = 0;
                std::vector<double> cutDist;
                std::vector<Point2> cutOuter;
                std::vector<Point2> cutInner;
                std::vector<double> cutTau;
            };
            std::vector<StripSliceData> strips(m);
            double                      blockPerimeter = 0.0;
            for (size_t k = 0; k < m; ++k) {
                auto &st       = strips[k];
                st.blockOffset = blockPerimeter;
                st.outer       = MakeCursor(buildChains[k].vertices);
                blockPerimeter += st.outer.Total();
                if (st.outer.Total() < profile.cornerWidth * 2 + 4)
                    return Fail(error, "lots", "short-front", block.id, curbChains[k].road->id, "front is too short after corner reservation");

                Ring innerPts;
                innerPts.push_back(buildChains[k].vertices.front());
                for (const auto &p : courtChains[k])
                    if (innerPts.back() != p)
                        innerPts.push_back(p);
                if (innerPts.back() != buildChains[k].vertices.back())
                    innerPts.push_back(buildChains[k].vertices.back());
                st.inner         = MakeCursor(std::move(innerPts));
                st.miterStartLen = Length(Sub(courtChains[k].front(), buildChains[k].vertices.front()));
                st.miterEndLen   = Length(Sub(buildChains[k].vertices.back(), courtChains[k].back()));

                const double a        = profile.cornerWidth;
                const double b        = st.outer.Total() - profile.cornerWidth;
                const double measured = std::llround((b - a) / kPlanarLimits.grid) * kPlanarLimits.grid;
                const auto   n        = std::max(1u, static_cast<uint32_t>(std::llround(measured / profile.frontage)));
                st.cutDist.resize(n + 1);
                st.cutOuter.resize(n + 1);
                st.cutInner.resize(n + 1);
                st.cutTau.resize(n + 1);
                for (uint32_t i = 0; i <= n; ++i) {
                    const double d = a + (b - a) * i / n;
                    Point2       pos{}, normal{}, hit{};
                    double       tau = 0;
                    EvalPolyline(st.outer, d, pos, normal);
                    if (!CastRayToPolyline(pos, normal, st.inner, hit, tau))
                        return Fail(error, "lots", "topology", block.id, curbChains[k].road->id, "orthogonal lot divider missed inner band");
                    if (i > 0 && tau <= st.cutTau[i - 1] + 1e-4)
                        return Fail(error, "lots", "topology", block.id, curbChains[k].road->id, "orthogonal lot dividers converge before courtyard");
                    st.cutDist[i]  = d;
                    st.cutOuter[i] = SnapPt(pos);
                    st.cutInner[i] = SnapPt(hit);
                    st.cutTau[i]   = tau;
                }
            }

            // Unify symmetric miter hits that differ only by grid-rounding noise so corner and neighbor lots share one vertex.
            for (size_t k = 0; k < m; ++k) {
                const size_t prev           = (k + m - 1) % m;
                auto        &stP            = strips[prev];
                auto        &stC            = strips[k];
                const double prevMiterStart = stP.inner.Total() - stP.miterEndLen;
                const bool   cOnMiter       = stC.cutTau.front() <= stC.miterStartLen + 1e-6;
                const bool   pOnMiter       = stP.cutTau.back() >= prevMiterStart - 1e-6;
                if (cOnMiter && pOnMiter && Length(Sub(stC.cutInner.front(), stP.cutInner.back())) <= 0.02) {
                    const auto shared    = SnapPt(Mul(Add(stC.cutInner.front(), stP.cutInner.back()), 0.5));
                    stC.cutInner.front() = shared;
                    stP.cutInner.back()  = shared;
                }
            }

            const auto appendOuterSpan = [](const PolylineCursor &outer, double d0, Point2 p0, double d1, Point2 p1, Ring &poly) {
                PushSnappedUnique(poly, p0);
                for (size_t i = 1; i + 1 < outer.pts.size(); ++i)
                    if (outer.cum[i] > d0 + 1e-6 && outer.cum[i] < d1 - 1e-6)
                        PushSnappedUnique(poly, outer.pts[i]);
                PushSnappedUnique(poly, p1);
            };
            const auto appendInnerReverse = [](const PolylineCursor &inner, double tauHigh, double tauLow, Ring &poly) {
                for (size_t i = inner.pts.size(); i > 0; --i) {
                    const auto idx = i - 1;
                    if (inner.cum[idx] < tauHigh - 1e-6 && inner.cum[idx] > tauLow + 1e-6)
                        PushSnappedUnique(poly, inner.pts[idx]);
                }
            };

            const size_t firstBlockLot = lots.size();
            for (size_t k = 0; k < m; ++k) {
                const size_t prev  = (k + m - 1) % m;
                const auto  &stP   = strips[prev];
                const auto  &stC   = strips[k];
                const auto  *roadP = curbChains[prev].road;
                const auto  *roadC = curbChains[k].road;

                Lot corner;
                corner.id     = block.id + "/corner/" + std::min(roadP->id, roadC->id) + "/" + std::max(roadP->id, roadC->id);
                corner.block  = block.id;
                corner.corner = true;
                const auto bk = buildChains[k].vertices.front();
                const auto kk = courtChains[k].front();
                appendOuterSpan(stP.outer, stP.cutDist.back(), stP.cutOuter.back(), stP.outer.Total(), bk, corner.polygon);
                appendOuterSpan(stC.outer, 0.0, bk, stC.cutDist.front(), stC.cutOuter.front(), corner.polygon);
                PushSnappedUnique(corner.polygon, stC.cutInner.front());
                if (stC.cutTau.front() > stC.miterStartLen + 1e-6) {
                    appendInnerReverse(stC.inner, stC.cutTau.front(), stC.miterStartLen, corner.polygon);
                    PushSnappedUnique(corner.polygon, kk);
                }
                const double prevMiterStart = stP.inner.Total() - stP.miterEndLen;
                if (stP.cutTau.back() < prevMiterStart - 1e-6) {
                    PushSnappedUnique(corner.polygon, kk);
                    appendInnerReverse(stP.inner, prevMiterStart, stP.cutTau.back(), corner.polygon);
                }
                PushSnappedUnique(corner.polygon, stP.cutInner.back());
                if (corner.polygon.size() > 1 && corner.polygon.front() == corner.polygon.back())
                    corner.polygon.pop_back();
                std::string why;
                if (!geometry::SnapRing(corner.polygon, kPlanarLimits, corner.polygon, why))
                    return Fail(error, "lots", "topology", corner.id, "polygon", why);
                corner.fronts.push_back({roadP->id, roadP->rank, stP.blockOffset + stP.cutDist.back(), stP.blockOffset + stP.outer.Total(),
                                         stP.cutOuter.back(), bk});
                corner.fronts.push_back({roadC->id, roadC->rank, stC.blockOffset, stC.blockOffset + stC.cutDist.front(), bk, stC.cutOuter.front()});
                corner.primary = (roadC->rank > roadP->rank || (roadC->rank == roadP->rank && roadC->id < roadP->id)) ? 1u : 0u;
                corner.district = block.district;
                if (!SolveLotFootprint(corner, profile.setback, error))
                    return false;
                lots.push_back(std::move(corner));
                if (profile.maxParcels > 0 && lots.size() > profile.maxParcels)
                    return Fail(error, "lots", "capacity", block.id, "maxParcels", "parcel capacity exceeded");

                const size_t n = stC.cutDist.size() - 1;
                for (size_t i = 0; i < n; ++i) {
                    Lot lot;
                    lot.id     = block.id + "/front/" + roadC->id + "/" + std::to_string(i);
                    lot.block  = block.id;
                    lot.corner = false;
                    appendOuterSpan(stC.outer, stC.cutDist[i], stC.cutOuter[i], stC.cutDist[i + 1], stC.cutOuter[i + 1], lot.polygon);
                    PushSnappedUnique(lot.polygon, stC.cutInner[i + 1]);
                    appendInnerReverse(stC.inner, stC.cutTau[i + 1], stC.cutTau[i], lot.polygon);
                    PushSnappedUnique(lot.polygon, stC.cutInner[i]);
                    if (lot.polygon.size() > 1 && lot.polygon.front() == lot.polygon.back())
                        lot.polygon.pop_back();
                    if (!geometry::SnapRing(lot.polygon, kPlanarLimits, lot.polygon, why))
                        return Fail(error, "lots", "topology", lot.id, "polygon", why);
                    lot.fronts.push_back({roadC->id, roadC->rank, stC.blockOffset + stC.cutDist[i], stC.blockOffset + stC.cutDist[i + 1],
                                          stC.cutOuter[i], stC.cutOuter[i + 1]});
                    lot.primary  = 0u;
                    lot.district = block.district;
                    if (!SolveLotFootprint(lot, profile.setback, error))
                        return false;
                    lots.push_back(std::move(lot));
                    if (profile.maxParcels > 0 && lots.size() > profile.maxParcels)
                        return Fail(error, "lots", "capacity", block.id, "maxParcels", "parcel capacity exceeded");
                }
            }

            double area = 0;
            for (size_t i = firstBlockLot; i < lots.size(); ++i)
                area += geometry::SignedArea(lots[i].polygon);
            const auto expected = geometry::SignedArea(block.buildable) - geometry::SignedArea(block.courtyard);
            return std::abs(area - expected) <= blockPerimeter * kPlanarLimits.grid * 2 ||
                   Fail(error, "lots", "coverage", block.id, "polygon", "frontage partition does not cover its band");
        }
        bool SubdivideBlockOBB(const CityBlock                 &block,
                               const std::vector<const Road *> &buildRoads,
                               const PlanningProfile           &profile,
                               std::vector<Lot>                &lots,
                               Diagnostic                      &error)
        {
            struct BuildableEdge {
                Point2      p0{}, p1{}, dir{};
                double      len      = 0;
                double      cumStart = 0;
                const Road *road     = nullptr;
            };
            const size_t               bn = block.buildable.size();
            std::vector<BuildableEdge> bedges;
            bedges.reserve(bn);
            double perimeter = 0.0;
            for (size_t i = 0; i < bn; ++i) {
                const auto  &p0  = block.buildable[i], &p1 = block.buildable[(i + 1) % bn];
                const auto   e   = Sub(p1, p0);
                const double len = Length(e);
                bedges.push_back({p0, p1, Mul(e, 1.0 / len), len, perimeter, buildRoads[i]});
                perimeter += len;
            }

            const auto buildCandidateLot = [&](const Ring &poly, Lot &outLot, Diagnostic &lotErr) -> bool {
                outLot         = {};
                outLot.block   = block.id;
                outLot.id      = block.id + "/obb/candidate";
                outLot.polygon = poly;
                std::vector<Frontage> rawFronts;
                for (size_t i = 0; i < poly.size(); ++i) {
                    const auto  &u0   = poly[i], &u1 = poly[(i + 1) % poly.size()];
                    const auto   ue   = Sub(u1, u0);
                    const double ulen = Length(ue);
                    if (ulen <= 0.01)
                        continue;
                    const auto ud = Mul(ue, 1.0 / ulen);
                    struct Hit {
                        double   t0 = 0, t1 = 0;
                        Frontage f;
                    };
                    std::vector<Hit> hits;
                    for (const auto &be : bedges) {
                        if (Dot(ud, be.dir) < 1.0 - 1e-4)
                            continue;
                        const double perp0 = std::abs(Cross2(be.p0, be.p1, u0)) / be.len;
                        const double perp1 = std::abs(Cross2(be.p0, be.p1, u1)) / be.len;
                        if (perp0 > 0.005 || perp1 > 0.005)
                            continue;
                        const double s0  = Dot(Sub(u0, be.p0), be.dir);
                        const double s1  = Dot(Sub(u1, be.p0), be.dir);
                        const double ov0 = std::max(0.0, std::min(s0, s1));
                        const double ov1 = std::min(be.len, std::max(s0, s1));
                        if (ov1 - ov0 <= 0.01)
                            continue;
                        const Point2 pa = Add(be.p0, Mul(be.dir, ov0));
                        const Point2 pb = Add(be.p0, Mul(be.dir, ov1));
                        const double t0 = Dot(Sub(pa, u0), ud);
                        const double t1 = Dot(Sub(pb, u0), ud);
                        hits.push_back({t0, t1, {be.road->id, be.road->rank, be.cumStart + ov0, be.cumStart + ov1, pa, pb}});
                    }
                    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.t0 < b.t0; });
                    for (const auto &h : hits) {
                        if (!rawFronts.empty() && rawFronts.back().road == h.f.road && Length(Sub(rawFronts.back().b, h.f.a)) <= 0.02) {
                            rawFronts.back().b  = h.f.b;
                            rawFronts.back().to = h.f.to;
                        } else {
                            rawFronts.push_back(h.f);
                        }
                    }
                }
                if (rawFronts.size() > 1 && rawFronts.front().road == rawFronts.back().road &&
                    Length(Sub(rawFronts.back().b, rawFronts.front().a)) <= 0.02) {
                    rawFronts.front().a    = rawFronts.back().a;
                    rawFronts.front().from = rawFronts.back().from;
                    rawFronts.pop_back();
                }
                std::erase_if(rawFronts, [&](const Frontage &f) { return Length(Sub(f.b, f.a)) <= profile.setback * 2 + 3.0; });
                if (rawFronts.empty())
                    return Fail(lotErr, "lots", "frontage", outLot.id, "frontage", "parcel has no buildable street frontage");

                size_t bestIdx = 0;
                for (size_t i = 1; i < rawFronts.size(); ++i) {
                    const auto &a = rawFronts[i], &b = rawFronts[bestIdx];
                    if (a.rank > b.rank || (a.rank == b.rank && a.road < b.road))
                        bestIdx = i;
                }
                // Bind at most one adjacent corner street in CCW (entering -> leaving) order for CityBuildings compatibility.
                const auto &prim  = rawFronts[bestIdx];
                size_t      after = rawFronts.size(), before = rawFronts.size();
                for (size_t i = 0; i < rawFronts.size(); ++i) {
                    if (i == bestIdx)
                        continue;
                    if (Length(Sub(prim.b, rawFronts[i].a)) <= 0.02)
                        after = i;
                    if (Length(Sub(rawFronts[i].b, prim.a)) <= 0.02)
                        before = i;
                }
                if (after < rawFronts.size()) {
                    outLot.fronts  = {prim, rawFronts[after]};
                    outLot.primary = 0u;
                    outLot.corner  = true;
                } else if (before < rawFronts.size()) {
                    outLot.fronts  = {rawFronts[before], prim};
                    outLot.primary = 1u;
                    outLot.corner  = true;
                } else {
                    outLot.fronts  = {prim};
                    outLot.primary = 0u;
                    outLot.corner  = false;
                }
                return SolveLotFootprint(outLot, profile.setback, lotErr);
            };

            const double     targetArea = profile.frontage * profile.depth;
            std::vector<Lot> leaves;
            auto             recurse = [&](auto &&self, const Ring &poly, uint32_t depth) -> bool {
                geometry::OrientedBox obb{};
                std::string           why;
                if (!geometry::MinimumAreaOBB(poly, kPlanarLimits, obb, why))
                    return Fail(error, "lots", "obb", block.id, "polygon", why);
                const double area = geometry::SignedArea(poly);
                const bool   done = depth >= 12 || area <= targetArea * 1.35 ||
                                  (2.0 * obb.halfU < profile.frontage * 1.5 && 2.0 * obb.halfV < profile.depth * 1.5);
                if (!done) {
                    const auto tryAxis = [&](Point2 splitDir, std::vector<Ring> &children) -> bool {
                        const double      span = std::max(obb.halfU, obb.halfV) * 2.0 + 4.0;
                        const Point2      la   = Sub(obb.center, Mul(splitDir, span));
                        const Point2      lb   = Add(obb.center, Mul(splitDir, span));
                        std::vector<Ring> leftLoops, rightLoops;
                        std::string       splitWhy;
                        if (!geometry::SplitSimplePolygon(poly, la, lb, kPlanarLimits, leftLoops, rightLoops, splitWhy))
                            return false;
                        if (leftLoops.empty() || rightLoops.empty())
                            return false;
                        children.clear();
                        children.reserve(leftLoops.size() + rightLoops.size());
                        for (auto &r : leftLoops)
                            children.push_back(std::move(r));
                        for (auto &r : rightLoops)
                            children.push_back(std::move(r));
                        for (const auto &child : children) {
                            Lot        probe;
                            Diagnostic probeErr;
                            if (!buildCandidateLot(child, probe, probeErr))
                                return false;
                        }
                        return true;
                    };
                    std::vector<Ring> children;
                    bool              didSplit = tryAxis(obb.axisV, children);
                    if (!didSplit && 2.0 * obb.halfV >= profile.frontage * 1.35)
                        didSplit = tryAxis(obb.axisU, children);
                    if (didSplit) {
                        for (const auto &child : children)
                            if (!self(self, child, depth + 1))
                                return false;
                        return true;
                    }
                }
                Lot leaf;
                if (!buildCandidateLot(poly, leaf, error))
                    return false;
                leaf.district = block.district;
                leaves.push_back(std::move(leaf));
                return profile.maxParcels == 0 || leaves.size() + lots.size() <= profile.maxParcels ||
                       Fail(error, "lots", "capacity", block.id, "maxParcels", "parcel capacity exceeded");
            };
            if (!recurse(recurse, block.buildable, 0))
                return false;

            struct SortKey {
                size_t      idx = 0;
                std::string road;
                double      midX = 0, midY = 0;
            };
            std::vector<SortKey> keys;
            keys.reserve(leaves.size());
            for (size_t i = 0; i < leaves.size(); ++i) {
                const auto &f = leaves[i].fronts[leaves[i].primary];
                keys.push_back({i, f.road, (f.a[0] + f.b[0]) * .5, (f.a[1] + f.b[1]) * .5});
            }
            std::sort(keys.begin(), keys.end(), [](const SortKey &a, const SortKey &b) {
                if (a.road != b.road)
                    return a.road < b.road;
                if (std::abs(a.midX - b.midX) > 1e-3)
                    return a.midX < b.midX;
                return a.midY < b.midY;
            });
            std::map<std::string, uint32_t> roadSlot;
            double                          coveredArea = 0;
            for (const auto &k : keys) {
                auto &lot = leaves[k.idx];
                lot.id    = block.id + "/obb/" + k.road + "/" + std::to_string(roadSlot[k.road]++);
                coveredArea += geometry::SignedArea(lot.polygon);
                lots.push_back(std::move(lot));
            }
            const double expected = geometry::SignedArea(block.buildable);
            return std::abs(coveredArea - expected) <= perimeter * kPlanarLimits.grid * 2 ||
                   Fail(error, "lots", "coverage", block.id, "polygon", "OBB partition does not cover buildable area");
        }
        double EvalBlockElevation(const CityBlock &block, Point2 p)
        {
            if (block.buildableElevations.size() != block.buildable.size() || block.buildable.empty())
                return 0.0;
            const size_t n = block.buildable.size();
            for (size_t i = 0; i < n; ++i) {
                const auto  &a  = block.buildable[i], &b = block.buildable[(i + 1) % n];
                const auto   ab = Sub(b, a);
                const double dd = Dot(ab, ab);
                if (dd <= 1e-18)
                    continue;
                const double t  = std::clamp(Dot(Sub(p, a), ab) / dd, 0.0, 1.0);
                const auto   pr = Add(a, Mul(ab, t));
                if (Length(Sub(p, pr)) <= 0.02)
                    return block.buildableElevations[i] + (block.buildableElevations[(i + 1) % n] - block.buildableElevations[i]) * t;
            }
            double wSum = 0.0, ySum = 0.0;
            for (size_t i = 0; i < n; ++i) {
                const auto   d = Sub(p, block.buildable[i]);
                const double w = 1.0 / (Dot(d, d) + 1e-6);
                wSum += w;
                ySum += w * block.buildableElevations[i];
            }
            return wSum > 0.0 ? ySum / wSum : 0.0;
        }
        void PopulateBlockAndLotElevations(CityBlock                 &block,
                                           const std::vector<double> &curbElev,
                                           std::vector<Lot>          &lots,
                                           size_t                     firstLotIndex)
        {
            if (curbElev.size() != block.curb.size())
                return;
            const bool hasSlope = std::any_of(curbElev.begin(), curbElev.end(), [](double y) { return std::abs(y) > 1e-6; });
            if (!hasSlope)
                return;
            const auto curbY = [&](Point2 p) -> double {
                double bestD = 1e18, bestY = 0.0;
                for (size_t i = 0; i < block.curb.size(); ++i) {
                    const double d = Length(Sub(block.curb[i], p));
                    if (d < bestD) {
                        bestD = d;
                        bestY = curbElev[i];
                        if (d < 1e-6)
                            break;
                    }
                }
                return bestY;
            };
            for (auto &strip : block.sidewalks) {
                strip.elevations.clear();
                strip.elevations.reserve(strip.curb.size());
                for (const auto &pt : strip.curb)
                    strip.elevations.push_back(curbY(pt));
            }
            block.buildableElevations.assign(block.buildable.size(), 0.0);
            for (size_t j = 0; j < block.buildable.size(); ++j) {
                double sum = 0.0;
                size_t cnt = 0;
                for (const auto &strip : block.sidewalks) {
                    for (size_t r = 0; r < strip.buildable.size(); ++r) {
                        if (Length(Sub(strip.buildable[r], block.buildable[j])) <= 1e-6) {
                            sum += strip.elevations[r];
                            ++cnt;
                        }
                    }
                }
                block.buildableElevations[j] = cnt > 0 ? sum / static_cast<double>(cnt) : curbY(block.buildable[j]);
            }
            for (size_t i = firstLotIndex; i < lots.size(); ++i) {
                auto  &lot  = lots[i];
                double minY = 1e18, maxY = -1e18;
                for (const auto &c : lot.footprint) {
                    const double y = EvalBlockElevation(block, c);
                    minY           = std::min(minY, y);
                    maxY           = std::max(maxY, y);
                }
                const auto  &front = lot.fronts[lot.primary];
                const double fMax  = std::max(EvalBlockElevation(block, front.a), EvalBlockElevation(block, front.b));
                lot.baseElevation   = std::max(maxY, fMax);
                lot.foundationDepth = std::max(0.0, lot.baseElevation - minY) + 0.3;
            }
        }
    } // namespace

    bool SubdivideCityBlock(CityBlock                       &block,
                            const std::vector<const Road *> &curbRoads,
                            const std::vector<double>       &curbElev,
                            const PlanningProfile           &profile,
                            std::vector<Lot>                &lots,
                            Diagnostic                      &error)
    {
        std::vector<double> sidewalkOffsets(curbRoads.size()), totalOffsets(curbRoads.size());
        for (size_t i = 0; i < curbRoads.size(); ++i) {
            sidewalkOffsets[i] = curbRoads[i]->sidewalk;
            totalOffsets[i]    = curbRoads[i]->sidewalk + profile.depth;
        }
        std::string           convexWhy;
        const bool            curbConvex = geometry::ValidateRing(block.curb, kPlanarLimits, true, convexWhy);
        std::vector<uint32_t> buildOwners;
        if (!InsetSingleLoop(block.curb, curbConvex, sidewalkOffsets, block.id, "sidewalk", "sidewalk inset split block into multiple components",
                             block.buildable, buildOwners, error))
            return false;

        std::vector<const Road *> buildRoads;
        std::vector<ChainRun>     curbChains, buildChains;
        if (!BuildSidewalkStrips(block, curbRoads, buildOwners, buildRoads, curbChains, buildChains, error))
            return false;

        const size_t lotsBeforeBlock = lots.size();
        if (profile.subdivision == SubdivisionMode::OBB_RECURSIVE) {
            if (!SubdivideBlockOBB(block, buildRoads, profile, lots, error))
                return false;
        } else {
            std::vector<uint32_t> courtOwners;
            if (!InsetSingleLoop(block.curb, curbConvex, totalOffsets, block.id, "courtyard", "courtyard inset split block into multiple holes",
                                 block.courtyard, courtOwners, error))
                return false;
            if (!SubdivideBlockPerimeter(block, curbChains, buildChains, courtOwners, profile, lots, error))
                return false;
        }
        PopulateBlockAndLotElevations(block, curbElev, lots, lotsBeforeBlock);
        return true;
    }
} // namespace sky::pcg::city::v2::detail
