//
// Created on 2026/12/16.
//

#include <pcg/city/ProceduralMesh.h>

#include <algorithm>
#include <cmath>
#include <core/hash/Sha256.h>
#include <limits>
#include <numbers>

namespace sky::pcg::city::v2 {
    namespace {
        using Vec3 = std::array<double, 3>;
        using Vec2 = std::array<double, 2>;

        Vec3 Sub3(Vec3 a, Vec3 b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
        Vec3 Add3(Vec3 a, Vec3 b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
        Vec3 Mul3(Vec3 a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
        double Dot3(Vec3 a, Vec3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
        Vec3 Cross3(Vec3 a, Vec3 b)
        {
            return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
        }
        double Len3(Vec3 a) { return std::sqrt(Dot3(a, a)); }
        Vec3 Norm3(Vec3 a, Vec3 fallback = {0.0, 1.0, 0.0})
        {
            const double l = Len3(a);
            return l > 1e-9 ? Mul3(a, 1.0 / l) : fallback;
        }

        double SignedArea2D(const geometry::Ring &ring)
        {
            double area = 0.0;
            for (size_t i = 0; i < ring.size(); ++i) {
                const auto &a = ring[i];
                const auto &b = ring[(i + 1) % ring.size()];
                area += a[0] * b[1] - b[0] * a[1];
            }
            return 0.5 * area;
        }

        void PushTri(std::vector<ProcVertex> &dst, Vec3 a, Vec2 uvA, Vec3 b, Vec2 uvB, Vec3 c, Vec2 uvC)
        {
            const Vec3   nRaw = Cross3(Sub3(b, a), Sub3(c, a));
            const double nLen = Len3(nRaw);
            if (!std::isfinite(nLen) || nLen < 1e-10) {
                return;
            }
            const Vec3 n = Mul3(nRaw, 1.0 / nLen);
            const Vec3 pts[3]{a, b, c};
            const Vec2 uvs[3]{uvA, uvB, uvC};
            for (int i = 0; i < 3; ++i) {
                ProcVertex v;
                v.pos[0]    = pts[i][0];
                v.pos[1]    = pts[i][1];
                v.pos[2]    = pts[i][2];
                v.normal[0] = n[0];
                v.normal[1] = n[1];
                v.normal[2] = n[2];
                v.uv[0]     = uvs[i][0];
                v.uv[1]     = uvs[i][1];
                dst.push_back(v);
            }
        }

        void PushQuad(std::vector<ProcVertex> &dst, Vec3 a, Vec2 uvA, Vec3 b, Vec2 uvB, Vec3 c, Vec2 uvC, Vec3 d, Vec2 uvD)
        {
            PushTri(dst, a, uvA, b, uvB, c, uvC);
            PushTri(dst, a, uvA, c, uvC, d, uvD);
        }

        void PushBox(std::vector<ProcVertex> &dst, Vec3 c, Vec3 halfSize, double yawRad, double uvScale = 1.0)
        {
            const double cs = std::cos(yawRad);
            const double sn = std::sin(yawRad);
            const auto   xf = [&](double lx, double ly, double lz) -> Vec3 {
                return {c[0] + lx * cs - lz * sn, c[1] + ly, c[2] + lx * sn + lz * cs};
            };
            const double hx = halfSize[0], hy = halfSize[1], hz = halfSize[2];
            const Vec3   v000 = xf(-hx, -hy, -hz), v100 = xf(hx, -hy, -hz), v110 = xf(hx, hy, -hz), v010 = xf(-hx, hy, -hz);
            const Vec3   v001 = xf(-hx, -hy, hz), v101 = xf(hx, -hy, hz), v111 = xf(hx, hy, hz), v011 = xf(-hx, hy, hz);
            const double uX = 2.0 * hx / std::max(uvScale, 1e-3);
            const double uY = 2.0 * hy / std::max(uvScale, 1e-3);
            const double uZ = 2.0 * hz / std::max(uvScale, 1e-3);

            // +Y top, -Y bottom, +Z front, -Z back, +X right, -X left (CCW outward)
            PushQuad(dst, v010, {0, 0}, v011, {0, uZ}, v111, {uX, uZ}, v110, {uX, 0});
            PushQuad(dst, v000, {0, 0}, v100, {uX, 0}, v101, {uX, uZ}, v001, {0, uZ});
            PushQuad(dst, v001, {0, 0}, v101, {uX, 0}, v111, {uX, uY}, v011, {0, uY});
            PushQuad(dst, v100, {0, 0}, v000, {uX, 0}, v010, {uX, uY}, v110, {0, uY});
            PushQuad(dst, v101, {0, 0}, v100, {uZ, 0}, v110, {uZ, uY}, v111, {0, uY});
            PushQuad(dst, v000, {0, 0}, v001, {uZ, 0}, v011, {uZ, uY}, v010, {0, uY});
        }

        uint64_t HashDeterministic(uint64_t seed, uint64_t index)
        {
            uint8_t bytes[16];
            for (int i = 0; i < 8; ++i) {
                bytes[i]     = static_cast<uint8_t>(seed >> (i * 8));
                bytes[i + 8] = static_cast<uint8_t>(index >> (i * 8));
            }
            const auto digest = Sha256(bytes);
            uint64_t   v      = 0;
            for (int i = 0; i < 8; ++i) {
                v = (v << 8) | digest[i];
            }
            return v;
        }

        double HashUnit(uint64_t seed, uint64_t index)
        {
            return static_cast<double>(HashDeterministic(seed, index) & 0xFFFFFFFFull) / 4294967295.0;
        }
    } // namespace

    void ComputeMeshTangents(ProcMesh &mesh)
    {
        for (auto &[mat, verts] : mesh.primitives) {
            for (size_t i = 0; i + 2 < verts.size(); i += 3) {
                auto &v0 = verts[i];
                auto &v1 = verts[i + 1];
                auto &v2 = verts[i + 2];

                const Vec3   p0{v0.pos[0], v0.pos[1], v0.pos[2]};
                const Vec3   p1{v1.pos[0], v1.pos[1], v1.pos[2]};
                const Vec3   p2{v2.pos[0], v2.pos[1], v2.pos[2]};
                const Vec3   e1   = Sub3(p1, p0);
                const Vec3   e2   = Sub3(p2, p0);
                const double du1  = v1.uv[0] - v0.uv[0];
                const double dv1  = v1.uv[1] - v0.uv[1];
                const double du2  = v2.uv[0] - v0.uv[0];
                const double dv2  = v2.uv[1] - v0.uv[1];
                const double det  = du1 * dv2 - du2 * dv1;
                const Vec3   n    = Norm3({v0.normal[0], v0.normal[1], v0.normal[2]});

                Vec3   t{};
                Vec3   b{};
                double handed = 1.0;
                if (std::abs(det) > 1e-10) {
                    const double inv = 1.0 / det;
                    t                = Mul3(Sub3(Mul3(e1, dv2), Mul3(e2, dv1)), inv);
                    b                = Mul3(Sub3(Mul3(e2, du1), Mul3(e1, du2)), inv);
                    // Gram-Schmidt orthogonalize T against N
                    t      = Norm3(Sub3(t, Mul3(n, Dot3(n, t))), std::abs(n[1]) < 0.99 ? Norm3(Cross3({0, 1, 0}, n)) : Vec3{1, 0, 0});
                    handed = Dot3(Cross3(n, t), b) < 0.0 ? -1.0 : 1.0;
                } else {
                    t = Norm3(std::abs(n[1]) < 0.99 ? Cross3({0, 1, 0}, n) : Cross3({1, 0, 0}, n));
                }

                for (size_t k = 0; k < 3; ++k) {
                    verts[i + k].tangent[0] = t[0];
                    verts[i + k].tangent[1] = t[1];
                    verts[i + k].tangent[2] = t[2];
                    verts[i + k].tangent[3] = handed;
                }
            }
        }
    }

    void AppendProcMeshToCityCell(const ProcMesh &mesh, CityCell &cell, const std::string &entity, const std::array<double, 3> &origin)
    {
        for (const auto &[mat, verts] : mesh.primitives) {
            if (verts.size() < 3) {
                continue;
            }
            auto      &prim  = cell[mat];
            const auto start = static_cast<uint32_t>(prim.vertices.size());
            const auto count = static_cast<uint32_t>((verts.size() / 3) * 3);
            prim.vertices.reserve(prim.vertices.size() + count);
            for (uint32_t i = 0; i < count; ++i) {
                const auto &v = verts[i];
                prim.vertices.push_back({v.pos[0] - origin[0], v.pos[1] - origin[1], v.pos[2] - origin[2], v.normal[0], v.normal[1], v.normal[2],
                                         v.uv[0], v.uv[1]});
            }
            prim.entities[entity].push_back({start, count});
        }
    }

    bool ExtrudePolygon(const geometry::Ring &ring,
                        double                yBottom,
                        double                yTop,
                        const std::string    &wallMaterial,
                        const std::string    &capMaterial,
                        double                uvScale,
                        ProcMesh             &out)
    {
        if (ring.size() < 3 || !std::isfinite(yBottom) || !std::isfinite(yTop) || yTop <= yBottom + 1e-4) {
            return false;
        }
        geometry::Ring ccw = ring;
        if (SignedArea2D(ccw) < 0.0) {
            std::reverse(ccw.begin(), ccw.end());
        }
        std::vector<geometry::Triangle> tris;
        std::string                     why;
        if (!geometry::Triangulate(ccw, {}, tris, why) || tris.empty()) {
            return false;
        }

        const double scale = std::max(uvScale, 1e-3);
        auto        &walls = out.primitives[wallMaterial];
        auto        &caps  = out.primitives[capMaterial];

        // Side walls: CCW in XZ means outward normal points to the right of each edge (a -> b).
        const double h = yTop - yBottom;
        for (size_t i = 0; i < ccw.size(); ++i) {
            const auto  &a    = ccw[i];
            const auto  &b    = ccw[(i + 1) % ccw.size()];
            const double eLen = std::hypot(b[0] - a[0], b[1] - a[1]);
            if (eLen < 1e-6) {
                continue;
            }
            const Vec3 p0{a[0], yBottom, a[1]};
            const Vec3 p1{b[0], yBottom, b[1]};
            const Vec3 p2{b[0], yTop, b[1]};
            const Vec3 p3{a[0], yTop, a[1]};
            // Right-hand outward winding: (p0, p3, p2, p1) has Cross(p3-p0, p2-p0) pointing outward in XZ!
            PushQuad(walls, p0, {0.0, 0.0}, p3, {0.0, h / scale}, p2, {eLen / scale, h / scale}, p1, {eLen / scale, 0.0});
        }

        // Top cap (+Y normal): Cross((a->c), (a->b)) points +Y when a,b,c is CCW in XZ.
        for (const auto &t : tris) {
            const auto &a = ccw[t[0]];
            const auto &b = ccw[t[1]];
            const auto &c = ccw[t[2]];
            PushTri(caps, {a[0], yTop, a[1]}, {a[0] / scale, a[1] / scale}, {c[0], yTop, c[1]}, {c[0] / scale, c[1] / scale},
                    {b[0], yTop, b[1]}, {b[0] / scale, b[1] / scale});
        }
        return true;
    }

    bool InsetPolygon(const geometry::Ring &ring, double distance, geometry::Ring &out)
    {
        if (ring.size() < 3 || !std::isfinite(distance) || distance <= 0.0) {
            return false;
        }
        geometry::Ring ccw = ring;
        if (SignedArea2D(ccw) < 0.0) {
            std::reverse(ccw.begin(), ccw.end());
        }
        const size_t n = ccw.size();
        out.clear();
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const auto  &prev = ccw[(i + n - 1) % n];
            const auto  &curr = ccw[i];
            const auto  &next = ccw[(i + 1) % n];
            const double e1x  = curr[0] - prev[0], e1z = curr[1] - prev[1];
            const double e2x  = next[0] - curr[0], e2z = next[1] - curr[1];
            const double l1   = std::hypot(e1x, e1z);
            const double l2   = std::hypot(e2x, e2z);
            if (l1 < 1e-6 || l2 < 1e-6) {
                return false;
            }
            // Inward left normals for CCW polygon in XZ.
            const double n1x = -e1z / l1, n1z = e1x / l1;
            const double n2x = -e2z / l2, n2z = e2x / l2;
            const double bx  = n1x + n2x;
            const double bz  = n1z + n2z;
            const double bL  = std::hypot(bx, bz);
            if (bL < 1e-5) {
                out.push_back({curr[0] + n1x * distance, curr[1] + n1z * distance});
                continue;
            }
            const double ux       = bx / bL;
            const double uz       = bz / bL;
            const double cosHalf  = std::max(ux * n1x + uz * n1z, 0.25); // clamp miter to 4x
            const double miterLen = distance / cosHalf;
            out.push_back({curr[0] + ux * miterLen, curr[1] + uz * miterLen});
        }
        return SignedArea2D(out) > 1e-3;
    }

    bool BevelPolygonCorners(const geometry::Ring &ring, double radius, uint32_t segments, geometry::Ring &out)
    {
        if (ring.size() < 3 || !std::isfinite(radius) || radius <= 0.0) {
            return false;
        }
        const uint32_t segs = std::clamp(segments, 1u, 16u);
        const size_t   n    = ring.size();
        out.clear();
        out.reserve(n * (segs + 1u));

        for (size_t i = 0; i < n; ++i) {
            const auto  &prev = ring[(i + n - 1) % n];
            const auto  &curr = ring[i];
            const auto  &next = ring[(i + 1) % n];
            const double v1x  = prev[0] - curr[0], v1z = prev[1] - curr[1];
            const double v2x  = next[0] - curr[0], v2z = next[1] - curr[1];
            const double l1   = std::hypot(v1x, v1z);
            const double l2   = std::hypot(v2x, v2z);
            if (l1 < 1e-5 || l2 < 1e-5) {
                out.push_back(curr);
                continue;
            }
            const double trim = std::min({radius, l1 * 0.4, l2 * 0.4});
            const double pAx  = curr[0] + (v1x / l1) * trim;
            const double pAz  = curr[1] + (v1z / l1) * trim;
            const double pBx  = curr[0] + (v2x / l2) * trim;
            const double pBz  = curr[1] + (v2z / l2) * trim;

            // Quadratic Bezier bevel arc from pA -> curr -> pB (smooth C1 tangent continuity).
            for (uint32_t s = 0; s <= segs; ++s) {
                const double t  = static_cast<double>(s) / static_cast<double>(segs);
                const double omt = 1.0 - t;
                const double x  = omt * omt * pAx + 2.0 * omt * t * curr[0] + t * t * pBx;
                const double z  = omt * omt * pAz + 2.0 * omt * t * curr[1] + t * t * pBz;
                if (out.empty() || std::hypot(out.back()[0] - x, out.back()[1] - z) > 1e-4) {
                    out.push_back({x, z});
                }
            }
        }
        return out.size() >= 3;
    }

    bool SweepProfileAlongPath(std::span<const path::Point>           centerline,
                               std::span<const std::array<double, 2>> profile2D,
                               const std::string                     &material,
                               bool                                   closedProfile,
                               double                                 uvScaleU,
                               double                                 uvScaleV,
                               ProcMesh                              &out)
    {
        if (centerline.size() < 2 || profile2D.size() < 2) {
            return false;
        }
        const size_t nPts  = centerline.size();
        const size_t nProf = profile2D.size();
        const double su    = std::max(uvScaleU, 1e-3);
        const double sv    = std::max(uvScaleV, 1e-3);

        // Precompute profile arc-lengths and path arc-lengths.
        std::vector<double> profDist(nProf, 0.0);
        for (size_t j = 1; j < nProf; ++j) {
            profDist[j] = profDist[j - 1] + std::hypot(profile2D[j][0] - profile2D[j - 1][0], profile2D[j][1] - profile2D[j - 1][1]);
        }

        std::vector<std::vector<Vec3>> rings(nPts, std::vector<Vec3>(nProf));
        std::vector<double>            pathDist(nPts, 0.0);

        for (size_t i = 0; i < nPts; ++i) {
            if (i > 0) {
                pathDist[i] = pathDist[i - 1] + Len3(Sub3(centerline[i], centerline[i - 1]));
            }
            Vec3 tangent{};
            if (i == 0) {
                tangent = Sub3(centerline[1], centerline[0]);
            } else if (i + 1 == nPts) {
                tangent = Sub3(centerline[i], centerline[i - 1]);
            } else {
                tangent = Add3(Norm3(Sub3(centerline[i], centerline[i - 1]), {1, 0, 0}),
                               Norm3(Sub3(centerline[i + 1], centerline[i]), {1, 0, 0}));
            }
            tangent      = Norm3(tangent, {1.0, 0.0, 0.0});
            const Vec3 upRef = std::abs(tangent[1]) > 0.95 ? Vec3{1.0, 0.0, 0.0} : Vec3{0.0, 1.0, 0.0};
            const Vec3 right = Norm3(Cross3(tangent, upRef), {0.0, 0.0, 1.0});
            const Vec3 up    = Norm3(Cross3(right, tangent), {0.0, 1.0, 0.0});

            for (size_t j = 0; j < nProf; ++j) {
                rings[i][j] = Add3(centerline[i], Add3(Mul3(right, profile2D[j][0]), Mul3(up, profile2D[j][1])));
            }
        }

        auto        &dst  = out.primitives[material];
        const size_t segs = closedProfile ? nProf : (nProf - 1);
        for (size_t i = 0; i + 1 < nPts; ++i) {
            const double v0 = pathDist[i] / sv;
            const double v1 = pathDist[i + 1] / sv;
            for (size_t j = 0; j < segs; ++j) {
                const size_t jNext = (j + 1) % nProf;
                const double u0    = profDist[j] / su;
                const double u1    = (jNext == 0 ? profDist.back() + std::hypot(profile2D[0][0] - profile2D.back()[0],
                                                                                profile2D[0][1] - profile2D.back()[1])
                                                 : profDist[jNext]) /
                                  su;
                PushQuad(dst, rings[i][j], {u0, v0}, rings[i + 1][j], {u0, v1}, rings[i + 1][jNext], {u1, v1}, rings[i][jNext], {u1, v0});
            }
        }
        return true;
    }

    bool BuildFacadeGridMesh(const geometry::Ring &footprint, double yBottom, double yTop, const FacadeGridSpec &spec, ProcMesh &out)
    {
        if (footprint.size() < 3 || yTop <= yBottom + 1.0 || spec.floorHeight <= 0.5 || spec.bayWidth <= 0.5) {
            return false;
        }
        geometry::Ring ccw = footprint;
        if (SignedArea2D(ccw) < 0.0) {
            std::reverse(ccw.begin(), ccw.end());
        }

        // Base solid core slightly inset by windowRecess so window openings show true recessed depth.
        geometry::Ring innerCore;
        if (!InsetPolygon(ccw, std::clamp(spec.windowRecess, 0.05, 0.5), innerCore)) {
            innerCore = ccw;
        }
        if (!ExtrudePolygon(innerCore, yBottom, yTop, spec.glassMaterial, spec.roofMaterial, 4.0, out)) {
            return false;
        }

        auto &walls = out.primitives[spec.wallMaterial];
        auto &trims = out.primitives[spec.trimMaterial];

        const double totalH  = yTop - yBottom;
        const double groundH = std::min(spec.groundHeight, totalH);
        const double upperH  = std::max(0.0, totalH - groundH);
        const uint32_t upperFloors = static_cast<uint32_t>(std::floor(upperH / spec.floorHeight + 1e-4));

        for (size_t e = 0; e < ccw.size(); ++e) {
            const auto  &a    = ccw[e];
            const auto  &b    = ccw[(e + 1) % ccw.size()];
            const double dx   = b[0] - a[0];
            const double dz   = b[1] - a[1];
            const double eLen = std::hypot(dx, dz);
            if (eLen < 1.0) {
                continue;
            }
            const double tx = dx / eLen, tz = dz / eLen;
            // Outward right normal of CCW edge (a -> b) in XZ.
            const double nx = tz, nz = -tx;
            const double yaw = std::atan2(tz, tx);

            const auto wallPoint = [&](double along, double y, double outOffset) -> Vec3 {
                return {a[0] + tx * along + nx * outOffset, y, a[1] + tz * along + nz * outOffset};
            };

            // Ground floor piers (arcade/shopfront rhythm).
            const uint32_t bays = std::max(1u, static_cast<uint32_t>(std::round(eLen / spec.bayWidth)));
            const double   bw   = eLen / static_cast<double>(bays);
            const double   pierW = std::min(std::max(0.45, bw * 0.22), bw * 0.4);
            for (uint32_t i = 0; i <= bays; ++i) {
                const double along = std::clamp(static_cast<double>(i) * bw, pierW * 0.5, eLen - pierW * 0.5);
                const Vec3   center = wallPoint(along, yBottom + groundH * 0.5, 0.0);
                PushBox(walls, center, {pierW * 0.5, groundH * 0.5, spec.windowRecess * 0.65}, yaw, 4.0);
            }
            // Ground floor cornice ledge.
            PushBox(trims, wallPoint(eLen * 0.5, yBottom + groundH, spec.ledgeDepth * 0.5),
                    {eLen * 0.5, spec.ledgeHeight * 0.5, spec.ledgeDepth * 0.5 + spec.windowRecess * 0.5}, yaw, 2.0);

            // Upper floors: spandrel bands + vertical mullions + optional balconies.
            for (uint32_t f = 0; f < upperFloors; ++f) {
                const double fBase   = yBottom + groundH + static_cast<double>(f) * spec.floorHeight;
                const double fTop    = std::min(yTop, fBase + spec.floorHeight);
                const double spandH  = std::max(0.3, (fTop - fBase) - std::min(spec.windowHeight, (fTop - fBase) * 0.8));

                // Horizontal spandrel slab band.
                PushBox(walls, wallPoint(eLen * 0.5, fBase + spandH * 0.5, 0.0),
                        {eLen * 0.5, spandH * 0.5, spec.windowRecess * 0.6}, yaw, 4.0);

                // Vertical mullions separating bays.
                const double winBase = fBase + spandH;
                const double winH    = std::max(0.2, fTop - winBase);
                for (uint32_t i = 0; i <= bays; ++i) {
                    const double along = std::clamp(static_cast<double>(i) * bw, spec.mullionWidth * 0.5, eLen - spec.mullionWidth * 0.5);
                    PushBox(trims, wallPoint(along, winBase + winH * 0.5, spec.mullionDepth * 0.25),
                            {spec.mullionWidth * 0.5, winH * 0.5, spec.windowRecess * 0.6 + spec.mullionDepth * 0.5}, yaw, 2.0);
                }

                // Optional balconies on alternating bays for residential/commercial depth.
                if (spec.addBalconies && bw >= 2.6 && f + 1 < upperFloors) {
                    for (uint32_t i = 0; i < bays; i += 2) {
                        const double along = (static_cast<double>(i) + 0.5) * bw;
                        const double balW  = bw * 0.72;
                        PushBox(walls, wallPoint(along, fBase + 0.12, spec.balconyDepth * 0.5),
                                {balW * 0.5, 0.12, spec.balconyDepth * 0.5}, yaw, 2.0);
                        PushBox(trims, wallPoint(along, fBase + 0.65, spec.balconyDepth - 0.06),
                                {balW * 0.5, 0.45, 0.06}, yaw, 2.0);
                    }
                }
            }

            // Roof parapet wall along perimeter.
            if (spec.parapetHeight > 0.05) {
                PushBox(walls, wallPoint(eLen * 0.5, yTop + spec.parapetHeight * 0.5, -spec.parapetWidth * 0.25),
                        {eLen * 0.5, spec.parapetHeight * 0.5, spec.parapetWidth * 0.5}, yaw, 4.0);
            }
        }
        return true;
    }

    bool BuildBridgeStructure(const BridgeSpec &spec, ProcMesh &out)
    {
        if (spec.centerline.size() < 2 || spec.deckWidth <= 1.0 || spec.deckThickness <= 0.2) {
            return false;
        }
        const double hw = spec.deckWidth * 0.5;
        const double dt = spec.deckThickness;

        // 1. Road deck top surface swept along centerline.
        const std::array<std::array<double, 2>, 2> deckTop{{{-hw, 0.02}, {hw, 0.02}}};
        if (!SweepProfileAlongPath(spec.centerline, deckTop, spec.deckMaterial, false, 4.0, 4.0, out)) {
            return false;
        }

        // 2. Trapezoidal concrete box girder underside.
        const std::array<std::array<double, 2>, 4> girder{{
            {-hw, 0.0},
            {-hw * 0.72, -dt},
            {hw * 0.72, -dt},
            {hw, 0.0},
        }};
        SweepProfileAlongPath(spec.centerline, girder, spec.girderMaterial, true, 4.0, 4.0, out);

        // 3. Left and right concrete/steel safety railings.
        const double rw = std::max(0.1, spec.railingWidth);
        const double rh = std::max(0.4, spec.railingHeight);
        const std::array<std::array<double, 2>, 4> leftRail{{
            {-hw, 0.0},
            {-hw + rw, 0.0},
            {-hw + rw, rh},
            {-hw, rh},
        }};
        const std::array<std::array<double, 2>, 4> rightRail{{
            {hw - rw, 0.0},
            {hw, 0.0},
            {hw, rh},
            {hw - rw, rh},
        }};
        SweepProfileAlongPath(spec.centerline, leftRail, spec.railingMaterial, true, 2.0, 2.0, out);
        SweepProfileAlongPath(spec.centerline, rightRail, spec.railingMaterial, true, 2.0, 2.0, out);

        // 4. Support piers spaced along the span down to groundY.
        if (spec.pierSpacing > 2.0 && spec.pierRadius > 0.2) {
            auto  &piers   = out.primitives[spec.girderMaterial];
            double accum   = 0.0;
            double nextPin = spec.pierSpacing * 0.5;
            for (size_t i = 0; i + 1 < spec.centerline.size(); ++i) {
                const Vec3   a    = spec.centerline[i];
                const Vec3   b    = spec.centerline[i + 1];
                const Vec3   seg  = Sub3(b, a);
                const double sLen = Len3(seg);
                if (sLen < 1e-5) {
                    continue;
                }
                const double yaw = std::atan2(seg[2], seg[0]);
                while (nextPin < accum + sLen - 1.0) {
                    const double t   = (nextPin - accum) / sLen;
                    const Vec3   pt  = Add3(a, Mul3(seg, t));
                    const double top = pt[1] - dt;
                    const double h   = top - spec.groundY;
                    if (h > 0.5) {
                        const double lateral = hw * 0.55;
                        const double nx      = -seg[2] / sLen;
                        const double nz      = seg[0] / sLen;
                        for (double side : {-1.0, 1.0}) {
                            const Vec3 pc{pt[0] + nx * side * lateral, spec.groundY + h * 0.5, pt[2] + nz * side * lateral};
                            PushBox(piers, pc, {spec.pierRadius, h * 0.5, spec.pierRadius}, yaw, 4.0);
                        }
                        // Pier cap cross-beam
                        PushBox(piers, {pt[0], top - 0.5, pt[2]}, {spec.pierRadius * 1.1, 0.5, hw * 0.72}, yaw, 4.0);
                    }
                    nextPin += spec.pierSpacing;
                }
                accum += sLen;
            }
        }
        return true;
    }

    uint32_t ScatterRooftopEquipment(const geometry::Ring     &roofRing,
                                     double                    roofY,
                                     uint64_t                  seed,
                                     const RooftopScatterSpec &spec,
                                     ProcMesh                 &out)
    {
        geometry::Ring safe;
        if (!InsetPolygon(roofRing, std::max(0.5, spec.edgeClearance), safe)) {
            return 0;
        }
        const double area = std::abs(SignedArea2D(safe));
        if (area < 12.0) {
            return 0;
        }
        double minX = std::numeric_limits<double>::max(), maxX = std::numeric_limits<double>::lowest();
        double minZ = minX, maxZ = maxX;
        for (const auto &p : safe) {
            minX = std::min(minX, p[0]);
            maxX = std::max(maxX, p[0]);
            minZ = std::min(minZ, p[1]);
            maxZ = std::max(maxZ, p[1]);
        }

        const uint32_t target = std::min(spec.maxUnits, std::max(1u, static_cast<uint32_t>(std::round(area * 0.01 * spec.densityPer100M2))));
        auto          &hvac   = out.primitives[spec.hvacMaterial];
        auto          &tower  = out.primitives[spec.towerMaterial];

        uint32_t placed = 0;
        for (uint32_t attempt = 0; attempt < target * 4u && placed < target; ++attempt) {
            const double x = minX + (maxX - minX) * HashUnit(seed, attempt * 5u + 1u);
            const double z = minZ + (maxZ - minZ) * HashUnit(seed, attempt * 5u + 2u);
            bool         inside = false;
            std::string  why;
            if (!geometry::Contains(safe, {x, z}, {}, inside, why) || !inside) {
                continue;
            }
            const double kind = HashUnit(seed, attempt * 5u + 3u);
            const double yaw  = HashUnit(seed, attempt * 5u + 4u) * std::numbers::pi * 0.5;
            if (placed == 0 && area >= 60.0) {
                // Staircase / elevator penthouse core.
                const double hx = 1.6 + HashUnit(seed, 901u) * 1.4;
                const double hz = 1.6 + HashUnit(seed, 902u) * 1.4;
                const double hy = 1.6 + HashUnit(seed, 903u) * 1.2;
                PushBox(tower, {x, roofY + hy, z}, {hx, hy, hz}, yaw, 4.0);
            } else if (kind < 0.72) {
                // Rooftop HVAC chiller box.
                const double hx = 0.7 + HashUnit(seed, attempt * 7u + 11u) * 0.9;
                const double hz = 0.5 + HashUnit(seed, attempt * 7u + 13u) * 0.7;
                const double hy = 0.45 + HashUnit(seed, attempt * 7u + 17u) * 0.45;
                PushBox(hvac, {x, roofY + hy, z}, {hx, hy, hz}, yaw, 2.0);
            } else {
                // Telecom mast / cooling stack.
                PushBox(hvac, {x, roofY + 2.4, z}, {0.14, 2.4, 0.14}, 0.0, 2.0);
            }
            ++placed;
        }
        return placed;
    }

} // namespace sky::pcg::city::v2
