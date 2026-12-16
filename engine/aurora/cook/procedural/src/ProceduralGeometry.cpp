//
// Pure-math procedural 3D modeling kernel (see ProceduralGeometry.h).
//

#include <aurora/cook/procedural/ProceduralGeometry.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace sky::aurora::cook {
namespace {

    float Cross2D(const Vector2 &a, const Vector2 &b, const Vector2 &c)
    {
        return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
    }

    float SignedPolygonArea2D(const std::vector<Vector2> &poly)
    {
        float area = 0.0f;
        for (size_t i = 0; i < poly.size(); ++i) {
            const Vector2 &a = poly[i];
            const Vector2 &b = poly[(i + 1) % poly.size()];
            area += (a.x * b.y - b.x * a.y);
        }
        return area * 0.5f;
    }

    bool PointInTriangle2D(const Vector2 &p, const Vector2 &a, const Vector2 &b, const Vector2 &c)
    {
        const float c1 = Cross2D(a, b, p);
        const float c2 = Cross2D(b, c, p);
        const float c3 = Cross2D(c, a, p);
        return c1 >= -1e-6f && c2 >= -1e-6f && c3 >= -1e-6f;
    }

    // Simple ear-clipping triangulation for a CCW 2D polygon without self-intersections.
    std::vector<uint32_t> TriangulatePolygon2D(const std::vector<Vector2> &poly)
    {
        std::vector<uint32_t> out;
        if (poly.size() < 3) {
            return out;
        }

        std::vector<uint32_t> verts(poly.size());
        for (size_t i = 0; i < poly.size(); ++i) {
            verts[i] = static_cast<uint32_t>(i);
        }

        size_t guard = poly.size() * poly.size() + 8;
        while (verts.size() > 3 && guard-- > 0) {
            bool clipped = false;
            for (size_t i = 0; i < verts.size(); ++i) {
                const uint32_t prev = verts[(i + verts.size() - 1) % verts.size()];
                const uint32_t curr = verts[i];
                const uint32_t next = verts[(i + 1) % verts.size()];

                if (Cross2D(poly[prev], poly[curr], poly[next]) <= 1e-6f) {
                    continue;
                }

                bool containsOther = false;
                for (size_t j = 0; j < verts.size(); ++j) {
                    const uint32_t test = verts[j];
                    if (test == prev || test == curr || test == next) {
                        continue;
                    }
                    if (PointInTriangle2D(poly[test], poly[prev], poly[curr], poly[next])) {
                        containsOther = true;
                        break;
                    }
                }
                if (containsOther) {
                    continue;
                }

                out.push_back(prev);
                out.push_back(curr);
                out.push_back(next);
                verts.erase(verts.begin() + static_cast<std::ptrdiff_t>(i));
                clipped = true;
                break;
            }
            if (!clipped) {
                // Fallback triangle fan on degenerate polygons.
                for (size_t i = 1; i + 1 < verts.size(); ++i) {
                    out.push_back(verts[0]);
                    out.push_back(verts[i]);
                    out.push_back(verts[i + 1]);
                }
                verts.clear();
                break;
            }
        }
        if (verts.size() == 3) {
            out.push_back(verts[0]);
            out.push_back(verts[1]);
            out.push_back(verts[2]);
        }
        return out;
    }

    Vector3 SafeNormalize(const Vector3 &v, const Vector3 &fallback = VEC3_Y)
    {
        const float len = v.Length();
        if (len < 1e-6f) {
            return fallback;
        }
        return v / len;
    }

    float Hash3D(int32_t x, int32_t y, int32_t z, uint32_t seed)
    {
        uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u +
                     static_cast<uint32_t>(z) * 2147483647u + seed * 1597334677u;
        h = (h ^ (h >> 13u)) * 1274126177u;
        h = h ^ (h >> 16u);
        return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x00FFFFFFu);
    }

    float SmoothStep(float t)
    {
        return t * t * (3.0f - 2.0f * t);
    }

    float ValueNoise3D(const Vector3 &p, uint32_t seed)
    {
        const int32_t ix = static_cast<int32_t>(std::floor(p.x));
        const int32_t iy = static_cast<int32_t>(std::floor(p.y));
        const int32_t iz = static_cast<int32_t>(std::floor(p.z));
        const float   fx = SmoothStep(p.x - static_cast<float>(ix));
        const float   fy = SmoothStep(p.y - static_cast<float>(iy));
        const float   fz = SmoothStep(p.z - static_cast<float>(iz));

        const float c000 = Hash3D(ix, iy, iz, seed);
        const float c100 = Hash3D(ix + 1, iy, iz, seed);
        const float c010 = Hash3D(ix, iy + 1, iz, seed);
        const float c110 = Hash3D(ix + 1, iy + 1, iz, seed);
        const float c001 = Hash3D(ix, iy, iz + 1, seed);
        const float c101 = Hash3D(ix + 1, iy, iz + 1, seed);
        const float c011 = Hash3D(ix, iy + 1, iz + 1, seed);
        const float c111 = Hash3D(ix + 1, iy + 1, iz + 1, seed);

        const float x00 = c000 + (c100 - c000) * fx;
        const float x10 = c010 + (c110 - c010) * fx;
        const float x01 = c001 + (c101 - c001) * fx;
        const float x11 = c011 + (c111 - c011) * fx;
        const float y0  = x00 + (x10 - x00) * fy;
        const float y1  = x01 + (x11 - x01) * fy;
        return (y0 + (y1 - y0) * fz) * 2.0f - 1.0f;
    }

    float AxisCoord(const Vector3 &p, GeometryAxis axis)
    {
        switch (axis) {
        case GeometryAxis::X:
            return p.x;
        case GeometryAxis::Y:
            return p.y;
        case GeometryAxis::Z:
        default:
            return p.z;
        }
    }

} // namespace

    void AppendGeometry(GeometryStreams &dst, const GeometryStreams &src)
    {
        if (src.positions.empty() || src.indices.empty()) {
            return;
        }
        const uint32_t baseVertex = static_cast<uint32_t>(dst.positions.size());
        dst.positions.insert(dst.positions.end(), src.positions.begin(), src.positions.end());

        if (src.normals.size() == src.positions.size()) {
            dst.normals.insert(dst.normals.end(), src.normals.begin(), src.normals.end());
        } else {
            dst.normals.insert(dst.normals.end(), src.positions.size(), VEC3_Y);
        }

        if (src.tangents.size() == src.positions.size()) {
            dst.tangents.insert(dst.tangents.end(), src.tangents.begin(), src.tangents.end());
        } else {
            dst.tangents.insert(dst.tangents.end(), src.positions.size(), Vector4(1.0f, 0.0f, 0.0f, 1.0f));
        }

        if (src.uvs.size() == src.positions.size()) {
            dst.uvs.insert(dst.uvs.end(), src.uvs.begin(), src.uvs.end());
        } else {
            dst.uvs.insert(dst.uvs.end(), src.positions.size(), Vector2(0.0f, 0.0f));
        }

        dst.indices.reserve(dst.indices.size() + src.indices.size());
        for (const uint32_t idx : src.indices) {
            dst.indices.push_back(baseVertex + idx);
        }
    }

    void TransformGeometry(GeometryStreams &streams, const Matrix4 &matrix)
    {
        if (streams.positions.empty()) {
            return;
        }
        const float det      = matrix.Determinant();
        const bool  singular = !std::isfinite(det) || std::abs(det) < 1e-8f;
        const bool  flipWind = !singular && det < 0.0f;
        const Matrix4 normalMat = singular ? Matrix4::Identity() : matrix.InverseTranspose();

        for (size_t i = 0; i < streams.positions.size(); ++i) {
            const Vector4 p      = matrix * Vector4(streams.positions[i].x, streams.positions[i].y, streams.positions[i].z, 1.0f);
            streams.positions[i] = {p.x, p.y, p.z};

            if (!singular && i < streams.normals.size()) {
                const Vector4 n    = normalMat * Vector4(streams.normals[i].x, streams.normals[i].y, streams.normals[i].z, 0.0f);
                streams.normals[i] = SafeNormalize({n.x, n.y, n.z});
            }
            if (!singular && i < streams.tangents.size()) {
                const Vector4 t     = matrix * Vector4(streams.tangents[i].x, streams.tangents[i].y, streams.tangents[i].z, 0.0f);
                const Vector3 tn    = SafeNormalize({t.x, t.y, t.z}, VEC3_X);
                const float   sign  = flipWind ? -streams.tangents[i].w : streams.tangents[i].w;
                streams.tangents[i] = {tn.x, tn.y, tn.z, sign};
            }
        }

        if (flipWind) {
            for (size_t i = 0; i + 2 < streams.indices.size(); i += 3) {
                std::swap(streams.indices[i + 1], streams.indices[i + 2]);
            }
        }
        if (singular) {
            ComputeNormalsAndTangents(streams, true);
        }
    }

    bool ComputeGeometryBounds(const GeometryStreams &streams, Vector3 &outMin, Vector3 &outMax)
    {
        if (streams.positions.empty()) {
            outMin = VEC3_ZERO;
            outMax = VEC3_ZERO;
            return false;
        }
        Vector3 lo = streams.positions[0];
        Vector3 hi = streams.positions[0];
        for (size_t i = 1; i < streams.positions.size(); ++i) {
            const auto &p = streams.positions[i];
            lo.x          = std::min(lo.x, p.x);
            lo.y          = std::min(lo.y, p.y);
            lo.z          = std::min(lo.z, p.z);
            hi.x          = std::max(hi.x, p.x);
            hi.y          = std::max(hi.y, p.y);
            hi.z          = std::max(hi.z, p.z);
        }
        outMin = lo;
        outMax = hi;
        return true;
    }

    void GenerateBoxUVs(GeometryStreams &streams, float tileScale)
    {
        const float scale = tileScale > 1e-5f ? tileScale : 1.0f;
        streams.uvs.resize(streams.positions.size());
        for (size_t i = 0; i < streams.positions.size(); ++i) {
            const Vector3 &p = streams.positions[i];
            const Vector3  n = i < streams.normals.size() ? streams.normals[i] : VEC3_Y;
            const float    ax = std::abs(n.x);
            const float    ay = std::abs(n.y);
            const float    az = std::abs(n.z);
            if (ay >= ax && ay >= az) {
                streams.uvs[i] = {p.x * scale, p.z * scale};
            } else if (ax >= ay && ax >= az) {
                streams.uvs[i] = {p.z * scale, p.y * scale};
            } else {
                streams.uvs[i] = {p.x * scale, p.y * scale};
            }
        }
    }

    void ComputeNormalsAndTangents(GeometryStreams &streams, bool smooth)
    {
        const size_t vCount = streams.positions.size();
        if (vCount == 0 || streams.indices.size() < 3) {
            return;
        }

        if (!smooth) {
            // Unweld triangles for crisp face normals when flat shading is requested.
            GeometryStreams unwelded;
            unwelded.positions.reserve(streams.indices.size());
            unwelded.normals.reserve(streams.indices.size());
            unwelded.tangents.reserve(streams.indices.size());
            unwelded.uvs.reserve(streams.indices.size());
            unwelded.indices.reserve(streams.indices.size());

            const bool hasUvs = (streams.uvs.size() == vCount);
            for (size_t i = 0; i + 2 < streams.indices.size(); i += 3) {
                const uint32_t ia = streams.indices[i];
                const uint32_t ib = streams.indices[i + 1];
                const uint32_t ic = streams.indices[i + 2];
                if (ia >= vCount || ib >= vCount || ic >= vCount) {
                    continue;
                }
                const Vector3 &pa = streams.positions[ia];
                const Vector3 &pb = streams.positions[ib];
                const Vector3 &pc = streams.positions[ic];
                const Vector3  n  = SafeNormalize((pb - pa).Cross(pc - pa));
                const Vector3  t  = SafeNormalize(pb - pa, (std::abs(n.y) < 0.99f ? VEC3_Y.Cross(n) : VEC3_X.Cross(n)));
                const Vector3  orthoT = SafeNormalize(t - n * n.Dot(t), VEC3_X);

                const uint32_t base = static_cast<uint32_t>(unwelded.positions.size());
                const uint32_t ids[3] = {ia, ib, ic};
                for (uint32_t k = 0; k < 3; ++k) {
                    const uint32_t srcIdx = ids[k];
                    unwelded.positions.push_back(streams.positions[srcIdx]);
                    unwelded.normals.push_back(n);
                    unwelded.tangents.emplace_back(orthoT.x, orthoT.y, orthoT.z, 1.0f);
                    unwelded.uvs.push_back(hasUvs ? streams.uvs[srcIdx] : Vector2(0.0f, 0.0f));
                    unwelded.indices.push_back(base + k);
                }
            }
            if (!hasUvs) {
                GenerateBoxUVs(unwelded);
            }
            streams = std::move(unwelded);
            return;
        }

        streams.normals.assign(vCount, VEC3_ZERO);
        for (size_t i = 0; i + 2 < streams.indices.size(); i += 3) {
            const uint32_t ia = streams.indices[i];
            const uint32_t ib = streams.indices[i + 1];
            const uint32_t ic = streams.indices[i + 2];
            if (ia >= vCount || ib >= vCount || ic >= vCount) {
                continue;
            }
            const Vector3 faceN = (streams.positions[ib] - streams.positions[ia]).Cross(streams.positions[ic] - streams.positions[ia]);
            streams.normals[ia] = streams.normals[ia] + faceN;
            streams.normals[ib] = streams.normals[ib] + faceN;
            streams.normals[ic] = streams.normals[ic] + faceN;
        }
        for (auto &n : streams.normals) {
            n = SafeNormalize(n);
        }
        if (streams.uvs.size() != vCount) {
            GenerateBoxUVs(streams);
        }

        std::vector<Vector3> tanAccum(vCount, VEC3_ZERO);
        std::vector<Vector3> bitanAccum(vCount, VEC3_ZERO);
        for (size_t i = 0; i + 2 < streams.indices.size(); i += 3) {
            const uint32_t ia = streams.indices[i];
            const uint32_t ib = streams.indices[i + 1];
            const uint32_t ic = streams.indices[i + 2];
            if (ia >= vCount || ib >= vCount || ic >= vCount) {
                continue;
            }
            const Vector3 e1  = streams.positions[ib] - streams.positions[ia];
            const Vector3 e2  = streams.positions[ic] - streams.positions[ia];
            const Vector2 d1  = streams.uvs[ib] - streams.uvs[ia];
            const Vector2 d2  = streams.uvs[ic] - streams.uvs[ia];
            const float   det = d1.x * d2.y - d1.y * d2.x;
            if (std::abs(det) < 1e-7f) {
                continue;
            }
            const float   inv = 1.0f / det;
            const Vector3 t   = (e1 * d2.y - e2 * d1.y) * inv;
            const Vector3 b   = (e2 * d1.x - e1 * d2.x) * inv;
            tanAccum[ia]      = tanAccum[ia] + t;
            tanAccum[ib]      = tanAccum[ib] + t;
            tanAccum[ic]      = tanAccum[ic] + t;
            bitanAccum[ia]    = bitanAccum[ia] + b;
            bitanAccum[ib]    = bitanAccum[ib] + b;
            bitanAccum[ic]    = bitanAccum[ic] + b;
        }

        streams.tangents.resize(vCount);
        for (size_t i = 0; i < vCount; ++i) {
            const Vector3 &n = streams.normals[i];
            Vector3        t = tanAccum[i] - n * n.Dot(tanAccum[i]);
            if (t.Length() < 1e-6f) {
                const Vector3 ref = std::abs(n.y) < 0.99f ? VEC3_Y : VEC3_X;
                t                 = SafeNormalize(ref.Cross(n), VEC3_X);
            } else {
                t = SafeNormalize(t, VEC3_X);
            }
            const float handed = n.Cross(t).Dot(bitanAccum[i]) < 0.0f ? -1.0f : 1.0f;
            streams.tangents[i] = {t.x, t.y, t.z, handed};
        }
    }

    GeometryStreams GenerateBox(const Vector3 &size, uint32_t segX, uint32_t segY, uint32_t segZ)
    {
        using namespace geometry_detail;
        GeometryStreams out;
        const float     w  = std::max(size.x, 1e-4f);
        const float     h  = std::max(size.y, 1e-4f);
        const float     d  = std::max(size.z, 1e-4f);
        const float     hw = w * 0.5f;
        const float     hh = h * 0.5f;
        const float     hd = d * 0.5f;
        const uint32_t  sx = std::clamp(segX, 1u, 64u);
        const uint32_t  sy = std::clamp(segY, 1u, 64u);
        const uint32_t  sz = std::clamp(segZ, 1u, 64u);

        auto EmitFace = [&](const Vector3 &origin, const Vector3 &uAxis, const Vector3 &vAxis, const Vector3 &normal,
                            float uLen, float vLen, uint32_t uSegs, uint32_t vSegs) {
            const uint32_t base = static_cast<uint32_t>(out.positions.size());
            const uint32_t row  = uSegs + 1;
            for (uint32_t iv = 0; iv <= vSegs; ++iv) {
                const float v = static_cast<float>(iv) / static_cast<float>(vSegs);
                for (uint32_t iu = 0; iu <= uSegs; ++iu) {
                    const float   u = static_cast<float>(iu) / static_cast<float>(uSegs);
                    const Vector3 p = origin + uAxis * (u * uLen) + vAxis * (v * vLen);
                    EmitVertex(out, p, normal, uAxis, 1.0f, {u, v});
                }
            }
            for (uint32_t iv = 0; iv < vSegs; ++iv) {
                for (uint32_t iu = 0; iu < uSegs; ++iu) {
                    const uint32_t a = base + iv * row + iu;
                    const uint32_t b = a + 1;
                    const uint32_t c = base + (iv + 1) * row + iu + 1;
                    const uint32_t dIdx = base + (iv + 1) * row + iu;
                    EmitTriangle(out, a, b, c);
                    EmitTriangle(out, a, c, dIdx);
                }
            }
        };

        EmitFace({ hw, -hh,  hd}, -VEC3_Z,  VEC3_Y,  VEC3_X, d, h, sz, sy); // +X
        EmitFace({-hw, -hh, -hd},  VEC3_Z,  VEC3_Y, -VEC3_X, d, h, sz, sy); // -X
        EmitFace({-hw,  hh,  hd},  VEC3_X, -VEC3_Z,  VEC3_Y, w, d, sx, sz); // +Y
        EmitFace({-hw, -hh, -hd},  VEC3_X,  VEC3_Z, -VEC3_Y, w, d, sx, sz); // -Y
        EmitFace({-hw, -hh,  hd},  VEC3_X,  VEC3_Y,  VEC3_Z, w, h, sx, sy); // +Z
        EmitFace({ hw, -hh, -hd}, -VEC3_X,  VEC3_Y, -VEC3_Z, w, h, sx, sy); // -Z
        return out;
    }

    GeometryStreams GenerateTorus(float majorRadius, float minorRadius, uint32_t majorSegments, uint32_t minorSegments)
    {
        using namespace geometry_detail;
        GeometryStreams out;
        const float     R = std::max(majorRadius, 1e-3f);
        const float     r = std::max(minorRadius, 1e-4f);
        const uint32_t  M = std::clamp(majorSegments, 6u, 128u);
        const uint32_t  m = std::clamp(minorSegments, 4u, 64u);

        for (uint32_t i = 0; i <= M; ++i) {
            const float u    = static_cast<float>(i) / static_cast<float>(M);
            const float phi  = 2.0f * PI * u;
            const float cosP = std::cos(phi);
            const float sinP = std::sin(phi);
            const Vector3 radial{cosP, 0.0f, sinP};
            const Vector3 tang{-sinP, 0.0f, cosP};

            for (uint32_t j = 0; j <= m; ++j) {
                const float v    = static_cast<float>(j) / static_cast<float>(m);
                const float th   = 2.0f * PI * v;
                const float cosT = std::cos(th);
                const float sinT = std::sin(th);

                const Vector3 n = SafeNormalize(radial * cosT + VEC3_Y * sinT);
                const Vector3 p = radial * (R + r * cosT) + VEC3_Y * (r * sinT);
                EmitVertex(out, p, n, tang, 1.0f, {u, v});
            }
        }

        const uint32_t row = m + 1;
        for (uint32_t i = 0; i < M; ++i) {
            for (uint32_t j = 0; j < m; ++j) {
                const uint32_t a = i * row + j;
                const uint32_t b = (i + 1) * row + j;
                const uint32_t c = (i + 1) * row + j + 1;
                const uint32_t d = i * row + j + 1;
                EmitTriangle(out, a, b, c);
                EmitTriangle(out, a, c, d);
            }
        }
        return out;
    }

    GeometryStreams GenerateStairs(float width, float height, float depth, uint32_t stepCount)
    {
        GeometryStreams out;
        const uint32_t  steps = std::clamp(stepCount, 1u, 128u);
        const float     w     = std::max(width, 1e-3f);
        const float     h     = std::max(height, 1e-3f);
        const float     d     = std::max(depth, 1e-3f);
        const float     stepD = d / static_cast<float>(steps);
        const float     stepH = h / static_cast<float>(steps);

        for (uint32_t i = 0; i < steps; ++i) {
            const float curH = stepH * static_cast<float>(i + 1);
            const float zPos = -d * 0.5f + stepD * (static_cast<float>(i) + 0.5f);
            auto        step = GenerateBox({w, curH, stepD}, 1, 1, 1);
            Matrix4     xform = Matrix4::Identity();
            xform[3][1]       = curH * 0.5f;
            xform[3][2]       = zPos;
            TransformGeometry(step, xform);
            AppendGeometry(out, step);
        }
        return out;
    }

    GeometryStreams GenerateArch(float width, float height, float depth, float thickness, uint32_t segments)
    {
        GeometryStreams out;
        const float     w     = std::max(width, 0.1f);
        const float     h     = std::max(height, 0.1f);
        const float     d     = std::max(depth, 0.05f);
        const float     thick = std::clamp(thickness, 0.02f, w * 0.45f);
        const uint32_t  segs  = std::clamp(segments, 4u, 64u);

        const float outerR  = w * 0.5f;
        const float innerR  = std::max(outerR - thick, 0.02f);
        const float pillarH = std::max(h - outerR, 0.0f);

        // Two supporting pillars below the spring line.
        if (pillarH > 1e-4f) {
            auto    leftPillar = GenerateBox({thick, pillarH, d}, 1, 1, 1);
            Matrix4 lx         = Matrix4::Identity();
            lx[3][0]           = -(innerR + thick * 0.5f);
            lx[3][1]           = pillarH * 0.5f;
            TransformGeometry(leftPillar, lx);
            AppendGeometry(out, leftPillar);

            auto    rightPillar = GenerateBox({thick, pillarH, d}, 1, 1, 1);
            Matrix4 rx          = Matrix4::Identity();
            rx[3][0]            = (innerR + thick * 0.5f);
            rx[3][1]            = pillarH * 0.5f;
            TransformGeometry(rightPillar, rx);
            AppendGeometry(out, rightPillar);
        }

        // Semicircular arch ring constructed as extruded voussoir segments.
        for (uint32_t i = 0; i < segs; ++i) {
            const float a0 = PI * static_cast<float>(i) / static_cast<float>(segs);
            const float a1 = PI * static_cast<float>(i + 1) / static_cast<float>(segs);
            std::vector<Vector2> quad = {
                {std::cos(a0) * innerR, std::sin(a0) * innerR + pillarH},
                {std::cos(a0) * outerR, std::sin(a0) * outerR + pillarH},
                {std::cos(a1) * outerR, std::sin(a1) * outerR + pillarH},
                {std::cos(a1) * innerR, std::sin(a1) * innerR + pillarH},
            };
            // Extrude in XZ centered in Y in [-d/2, +d/2] -> swap Y/Z to align arch in XY with depth centered in [-d/2, +d/2].
            auto segMesh = GenerateExtrude(quad, d, true, true);
            for (auto &p : segMesh.positions) {
                const float origY = p.y;
                const float origZ = p.z;
                p.y               = origZ;
                p.z               = origY;
            }
            // Swapping Y and Z is a reflection (det = -1); restore outward triangle winding before computing normals.
            for (size_t t = 0; t + 2 < segMesh.indices.size(); t += 3) {
                std::swap(segMesh.indices[t + 1], segMesh.indices[t + 2]);
            }
            ComputeNormalsAndTangents(segMesh, false);
            AppendGeometry(out, segMesh);
        }
        return out;
    }

    GeometryStreams GenerateExtrude(const std::vector<Vector2> &inPolygon, float height, bool capTop, bool capBottom)
    {
        using namespace geometry_detail;
        GeometryStreams out;
        if (inPolygon.size() < 3 || !std::isfinite(height) || std::abs(height) < 1e-5f) {
            return out;
        }

        std::vector<Vector2> poly = inPolygon;
        if (SignedPolygonArea2D(poly) < 0.0f) {
            std::reverse(poly.begin(), poly.end());
        }

        const float h     = std::abs(height);
        const float halfH = h * 0.5f;
        const auto  tris  = TriangulatePolygon2D(poly);

        if (capTop && !tris.empty()) {
            const uint32_t base = static_cast<uint32_t>(out.positions.size());
            for (const auto &pt : poly) {
                EmitVertex(out, {pt.x, halfH, pt.y}, VEC3_Y, VEC3_X, 1.0f, {pt.x, pt.y});
            }
            for (size_t i = 0; i + 2 < tris.size(); i += 3) {
                // CCW in (x, z) looking from +Y maps to (a, c, b) in right-handed Y-up space.
                EmitTriangle(out, base + tris[i], base + tris[i + 2], base + tris[i + 1]);
            }
        }

        if (capBottom && !tris.empty()) {
            const uint32_t base = static_cast<uint32_t>(out.positions.size());
            for (const auto &pt : poly) {
                EmitVertex(out, {pt.x, -halfH, pt.y}, -VEC3_Y, VEC3_X, 1.0f, {pt.x, pt.y});
            }
            for (size_t i = 0; i + 2 < tris.size(); i += 3) {
                EmitTriangle(out, base + tris[i], base + tris[i + 1], base + tris[i + 2]);
            }
        }

        // Side walls with crisp normals and arc-length UVs.
        float uCursor = 0.0f;
        for (size_t i = 0; i < poly.size(); ++i) {
            const Vector2 &a   = poly[i];
            const Vector2 &b   = poly[(i + 1) % poly.size()];
            const Vector2  e   = b - a;
            const float    len = std::hypot(e.x, e.y);
            if (len < 1e-6f) {
                continue;
            }
            // Outward normal for CCW polygon in XZ plane (x, z): (+dz, 0, -dx).
            const Vector3 n = SafeNormalize({e.y, 0.0f, -e.x}, VEC3_X);
            const Vector3 t = SafeNormalize({e.x, 0.0f, e.y}, VEC3_Z);

            const uint32_t v0 = EmitVertex(out, {a.x, -halfH, a.y}, n, t, 1.0f, {uCursor, 0.0f});
            const uint32_t v1 = EmitVertex(out, {b.x, -halfH, b.y}, n, t, 1.0f, {uCursor + len, 0.0f});
            const uint32_t v2 = EmitVertex(out, {b.x,  halfH, b.y}, n, t, 1.0f, {uCursor + len, h});
            const uint32_t v3 = EmitVertex(out, {a.x,  halfH, a.y}, n, t, 1.0f, {uCursor, h});
            EmitTriangle(out, v0, v2, v1);
            EmitTriangle(out, v0, v3, v2);
            uCursor += len;
        }
        return out;
    }

    GeometryStreams GenerateLathe(const std::vector<Vector2> &profile, uint32_t segments)
    {
        using namespace geometry_detail;
        GeometryStreams out;
        if (profile.size() < 2) {
            return out;
        }
        const uint32_t segs = std::clamp(segments, 4u, 128u);

        // Precompute cumulative arc length for V coordinate and 2D profile normals.
        std::vector<float>   vCoords(profile.size(), 0.0f);
        std::vector<Vector2> profNormals(profile.size(), {1.0f, 0.0f});
        float                totalLen = 0.0f;
        for (size_t i = 1; i < profile.size(); ++i) {
            totalLen += std::hypot(profile[i].x - profile[i - 1].x, profile[i].y - profile[i - 1].y);
            vCoords[i] = totalLen;
        }
        if (totalLen > 1e-6f) {
            for (auto &v : vCoords) {
                v /= totalLen;
            }
        }
        for (size_t i = 0; i < profile.size(); ++i) {
            const Vector2 prev = profile[i > 0 ? i - 1 : i];
            const Vector2 next = profile[i + 1 < profile.size() ? i + 1 : i];
            const float   dr   = next.x - prev.x;
            const float   dy   = next.y - prev.y;
            const float   len  = std::hypot(dr, dy);
            if (len > 1e-6f) {
                profNormals[i] = {dy / len, -dr / len};
            }
        }

        const uint32_t row = static_cast<uint32_t>(profile.size());
        for (uint32_t s = 0; s <= segs; ++s) {
            const float u    = static_cast<float>(s) / static_cast<float>(segs);
            const float phi  = 2.0f * PI * u;
            const float cosP = std::cos(phi);
            const float sinP = std::sin(phi);
            const Vector3 tang{-sinP, 0.0f, cosP};

            for (size_t i = 0; i < profile.size(); ++i) {
                const float   r = std::max(profile[i].x, 0.0f);
                const float   y = profile[i].y;
                const Vector3 p{r * cosP, y, r * sinP};
                const Vector3 n = SafeNormalize({profNormals[i].x * cosP, profNormals[i].y, profNormals[i].x * sinP});
                EmitVertex(out, p, n, tang, 1.0f, {u, vCoords[i]});
            }
        }

        for (uint32_t s = 0; s < segs; ++s) {
            for (uint32_t i = 0; i + 1 < row; ++i) {
                const uint32_t a = s * row + i;
                const uint32_t b = (s + 1) * row + i;
                const uint32_t c = (s + 1) * row + i + 1;
                const uint32_t d = s * row + i + 1;
                EmitTriangle(out, a, c, b);
                EmitTriangle(out, a, d, c);
            }
        }
        return out;
    }

    GeometryStreams GenerateSweep(const std::vector<Vector2> &profile,
                                  const std::vector<Vector3> &path,
                                  const std::vector<float>   &scales,
                                  bool                        closedProfile,
                                  bool                        capEnds)
    {
        using namespace geometry_detail;
        GeometryStreams out;
        if (profile.size() < 2 || path.size() < 2) {
            return out;
        }

        std::vector<Vector2> ring = profile;
        if (closedProfile && ring.size() >= 3) {
            ring.push_back(ring.front());
        }

        const size_t         ringCount = ring.size();
        std::vector<Vector3> tangents(path.size());
        std::vector<Vector3> normals(path.size());
        std::vector<Vector3> binormals(path.size());

        for (size_t i = 0; i < path.size(); ++i) {
            Vector3 dir;
            if (i == 0) {
                dir = path[1] - path[0];
            } else if (i + 1 == path.size()) {
                dir = path[i] - path[i - 1];
            } else {
                dir = path[i + 1] - path[i - 1];
            }
            tangents[i] = SafeNormalize(dir, VEC3_Z);
        }

        // Initial frame + parallel transport along path to prevent Frenet twist flips.
        const Vector3 initRef = std::abs(tangents[0].Dot(VEC3_Y)) < 0.95f ? VEC3_Y : VEC3_X;
        normals[0]            = SafeNormalize(initRef.Cross(tangents[0]), VEC3_X);
        binormals[0]          = SafeNormalize(tangents[0].Cross(normals[0]), VEC3_Y);
        for (size_t i = 1; i < path.size(); ++i) {
            Vector3 proj = normals[i - 1] - tangents[i] * tangents[i].Dot(normals[i - 1]);
            normals[i]   = SafeNormalize(proj, normals[i - 1]);
            binormals[i] = SafeNormalize(tangents[i].Cross(normals[i]), binormals[i - 1]);
        }

        float pathV = 0.0f;
        for (size_t i = 0; i < path.size(); ++i) {
            if (i > 0) {
                pathV += (path[i] - path[i - 1]).Length();
            }
            const float sc = (i < scales.size() && scales[i] > 1e-4f) ? scales[i] : 1.0f;
            for (size_t j = 0; j < ringCount; ++j) {
                const float   u = static_cast<float>(j) / static_cast<float>(std::max<size_t>(ringCount - 1, 1));
                const Vector3 localOffset = normals[i] * (ring[j].x * sc) + binormals[i] * (ring[j].y * sc);
                const Vector3 p           = path[i] + localOffset;
                const Vector3 n           = SafeNormalize(localOffset, normals[i]);
                EmitVertex(out, p, n, tangents[i], 1.0f, {u, pathV});
            }
        }

        const uint32_t row = static_cast<uint32_t>(ringCount);
        for (size_t i = 0; i + 1 < path.size(); ++i) {
            for (uint32_t j = 0; j + 1 < row; ++j) {
                const uint32_t a = static_cast<uint32_t>(i) * row + j;
                const uint32_t b = a + 1;
                const uint32_t c = static_cast<uint32_t>(i + 1) * row + j + 1;
                const uint32_t d = static_cast<uint32_t>(i + 1) * row + j;
                EmitTriangle(out, a, b, c);
                EmitTriangle(out, a, c, d);
            }
        }

        if (capEnds && closedProfile && profile.size() >= 3) {
            std::vector<Vector2> ccw = profile;
            if (SignedPolygonArea2D(ccw) < 0.0f) {
                std::reverse(ccw.begin(), ccw.end());
            }
            const auto tris = TriangulatePolygon2D(ccw);
            auto EmitCap    = [&](size_t pathIdx, bool flip) {
                const float    sc   = (pathIdx < scales.size() && scales[pathIdx] > 1e-4f) ? scales[pathIdx] : 1.0f;
                const Vector3  capN = flip ? -tangents[pathIdx] : tangents[pathIdx];
                const uint32_t base = static_cast<uint32_t>(out.positions.size());
                for (const auto &pt : ccw) {
                    const Vector3 p = path[pathIdx] + normals[pathIdx] * (pt.x * sc) + binormals[pathIdx] * (pt.y * sc);
                    EmitVertex(out, p, capN, normals[pathIdx], 1.0f, {pt.x, pt.y});
                }
                for (size_t t = 0; t + 2 < tris.size(); t += 3) {
                    if (flip) {
                        EmitTriangle(out, base + tris[t], base + tris[t + 2], base + tris[t + 1]);
                    } else {
                        EmitTriangle(out, base + tris[t], base + tris[t + 1], base + tris[t + 2]);
                    }
                }
            };
            EmitCap(0, true);
            EmitCap(path.size() - 1, false);
        }

        ComputeNormalsAndTangents(out, true);
        return out;
    }

    GeometryStreams BuildRawMesh(std::vector<Vector3>  positions,
                                 std::vector<uint32_t> indices,
                                 std::vector<Vector3>  normals,
                                 std::vector<Vector2>  uvs,
                                 bool                  smoothNormals)
    {
        GeometryStreams out;
        out.positions = std::move(positions);
        out.indices   = std::move(indices);
        out.normals   = std::move(normals);
        out.uvs       = std::move(uvs);

        if (out.positions.empty() || out.indices.size() < 3) {
            out = {};
            return out;
        }
        if (out.normals.size() != out.positions.size()) {
            ComputeNormalsAndTangents(out, smoothNormals);
        } else {
            if (out.uvs.size() != out.positions.size()) {
                GenerateBoxUVs(out);
            }
            out.tangents.resize(out.positions.size(), Vector4(1.0f, 0.0f, 0.0f, 1.0f));
        }
        return out;
    }

    GeometryStreams MirrorGeometry(const GeometryStreams &src,
                                   bool                   mirrorX,
                                   bool                   mirrorY,
                                   bool                   mirrorZ,
                                   bool                   keepOriginal)
    {
        GeometryStreams out;
        const int       xs[2] = {1, mirrorX ? -1 : 1};
        const int       ys[2] = {1, mirrorY ? -1 : 1};
        const int       zs[2] = {1, mirrorZ ? -1 : 1};
        const int       nx    = mirrorX ? 2 : 1;
        const int       ny    = mirrorY ? 2 : 1;
        const int       nz    = mirrorZ ? 2 : 1;

        for (int ix = 0; ix < nx; ++ix) {
            for (int iy = 0; iy < ny; ++iy) {
                for (int iz = 0; iz < nz; ++iz) {
                    const bool isIdentity = (xs[ix] == 1 && ys[iy] == 1 && zs[iz] == 1);
                    if (isIdentity && !keepOriginal) {
                        continue;
                    }
                    GeometryStreams copy = src;
                    if (!isIdentity) {
                        Matrix4 m = Matrix4::Identity();
                        m[0][0]   = static_cast<float>(xs[ix]);
                        m[1][1]   = static_cast<float>(ys[iy]);
                        m[2][2]   = static_cast<float>(zs[iz]);
                        TransformGeometry(copy, m);
                    }
                    AppendGeometry(out, copy);
                }
            }
        }
        return out;
    }

    void ApplyTaperModifier(GeometryStreams &streams, float factor, GeometryAxis axis)
    {
        Vector3 lo;
        Vector3 hi;
        if (!ComputeGeometryBounds(streams, lo, hi)) {
            return;
        }
        const float minA = AxisCoord(lo, axis);
        const float maxA = AxisCoord(hi, axis);
        const float span = std::max(maxA - minA, 1e-5f);

        for (auto &p : streams.positions) {
            const float t = (AxisCoord(p, axis) - minA) / span;
            const float s = std::max(1.0f + (factor - 1.0f) * t, 0.01f);
            if (axis == GeometryAxis::X) {
                p.y *= s;
                p.z *= s;
            } else if (axis == GeometryAxis::Y) {
                p.x *= s;
                p.z *= s;
            } else {
                p.x *= s;
                p.y *= s;
            }
        }
        ComputeNormalsAndTangents(streams, true);
    }

    void ApplyTwistModifier(GeometryStreams &streams, float angleRadians, GeometryAxis axis)
    {
        Vector3 lo;
        Vector3 hi;
        if (!ComputeGeometryBounds(streams, lo, hi)) {
            return;
        }
        const float minA = AxisCoord(lo, axis);
        const float maxA = AxisCoord(hi, axis);
        const float span = std::max(maxA - minA, 1e-5f);

        for (auto &p : streams.positions) {
            const float t = (AxisCoord(p, axis) - minA) / span;
            const float a = angleRadians * t;
            const float c = std::cos(a);
            const float s = std::sin(a);
            if (axis == GeometryAxis::X) {
                const float ny = p.y * c - p.z * s;
                const float nz = p.y * s + p.z * c;
                p.y            = ny;
                p.z            = nz;
            } else if (axis == GeometryAxis::Y) {
                const float nx = p.x * c - p.z * s;
                const float nz = p.x * s + p.z * c;
                p.x            = nx;
                p.z            = nz;
            } else {
                const float nx = p.x * c - p.y * s;
                const float ny = p.x * s + p.y * c;
                p.x            = nx;
                p.y            = ny;
            }
        }
        ComputeNormalsAndTangents(streams, true);
    }

    void ApplyBendModifier(GeometryStreams &streams, float angleRadians, GeometryAxis axis)
    {
        if (std::abs(angleRadians) < 1e-4f) {
            return;
        }
        Vector3 lo;
        Vector3 hi;
        if (!ComputeGeometryBounds(streams, lo, hi)) {
            return;
        }
        const float minA   = AxisCoord(lo, axis);
        const float maxA   = AxisCoord(hi, axis);
        const float span   = std::max(maxA - minA, 1e-5f);
        const float radius = span / angleRadians;

        for (auto &p : streams.positions) {
            const float t = (AxisCoord(p, axis) - minA) / span;
            const float a = angleRadians * t;
            const float c = std::cos(a);
            const float s = std::sin(a);
            if (axis == GeometryAxis::Y) {
                const float r = radius - p.x;
                p.x           = radius - r * c;
                p.y           = minA + r * s;
            } else if (axis == GeometryAxis::X) {
                const float r = radius - p.y;
                p.y           = radius - r * c;
                p.x           = minA + r * s;
            } else {
                const float r = radius - p.x;
                p.x           = radius - r * c;
                p.z           = minA + r * s;
            }
        }
        ComputeNormalsAndTangents(streams, true);
    }

    void ApplyNoiseDisplaceModifier(GeometryStreams &streams, float amplitude, float frequency, uint32_t seed)
    {
        if (std::abs(amplitude) < 1e-6f || streams.positions.empty()) {
            return;
        }
        if (streams.normals.size() != streams.positions.size()) {
            ComputeNormalsAndTangents(streams, true);
        }
        const float freq = std::max(frequency, 1e-4f);
        for (size_t i = 0; i < streams.positions.size(); ++i) {
            const float n       = ValueNoise3D(streams.positions[i] * freq, seed);
            streams.positions[i] = streams.positions[i] + streams.normals[i] * (n * amplitude);
        }
        ComputeNormalsAndTangents(streams, true);
    }

} // namespace sky::aurora::cook
