//
// Core-only Signed Distance Field (SDF) organic sculpting kernel (see ProceduralSdf.h).
//

#include <aurora/cook/procedural/ProceduralSdf.h>

#include <core/math/MathUtil.h>
#include <core/math/Matrix3.h>
#include <core/math/Quaternion.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sky::aurora::cook {
namespace {

    constexpr uint32_t kMinResolution = 12u;
    constexpr uint32_t kMaxResolution = 192u;
    constexpr uint32_t kBlockSize     = 8u;
    constexpr float    kBigDist       = 1.0e6f;

    struct CompiledPrimitive {
        SdfPrimitiveKind kind           = SdfPrimitiveKind::SPHERE;
        SdfBooleanOp     op             = SdfBooleanOp::SMOOTH_UNION;
        Vector3          center         = VEC3_ZERO;
        Matrix3          invRot         = Matrix3::Identity();
        bool             hasRotation    = false;
        Vector3          radii          = {0.5f, 0.5f, 0.5f};
        Vector3          pointA         = VEC3_ZERO;
        Vector3          pointB         = {0.0f, 1.0f, 0.0f};
        Vector3          ba             = {0.0f, 1.0f, 0.0f};
        float            baDot          = 1.0f;
        float            radiusA        = 0.2f;
        float            radiusB        = 0.2f;
        float            roundness      = 0.0f;
        float            smoothness     = 0.04f;
        bool             mirrorX        = false;
        uint32_t         materialSlot   = 0;
        bool             assignMaterial = true;
    };

    struct CompiledDetail {
        SdfDetailKind kind           = SdfDetailKind::FBM;
        float         amplitude      = 0.0f;
        float         frequency      = 24.0f;
        uint32_t      octaves        = 3;
        uint32_t      seed           = 1337u;
        Vector3       flowAxis       = {0.0f, -1.0f, 0.0f};
        float         invFlowStretch = 0.22f;
        bool          filterMaterial = false;
        uint32_t      materialSlot   = 0;
        bool          useRegion      = false;
        Vector3       regionCenter   = VEC3_ZERO;
        float         regionRadius   = 1.0f;
        float         regionFalloff  = 0.1f;
    };

    inline bool IsFiniteVec3(const Vector3 &v)
    {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    }

    inline Vector3 SafeNorm(const Vector3 &v, const Vector3 &fallback = VEC3_Y)
    {
        const float lenSq = v.x * v.x + v.y * v.y + v.z * v.z;
        if (lenSq <= 1e-12f || !std::isfinite(lenSq)) {
            return fallback;
        }
        return v * (1.0f / std::sqrt(lenSq));
    }

    inline float SmoothMinCubic(float a, float b, float k)
    {
        if (k <= 1e-6f) {
            return std::min(a, b);
        }
        const float h = std::max(k - std::abs(a - b), 0.0f) / k;
        return std::min(a, b) - h * h * h * k * (1.0f / 6.0f);
    }

    inline float SmoothMaxCubic(float a, float b, float k)
    {
        return -SmoothMinCubic(-a, -b, k);
    }

    inline Vector3 RotatePoint(const Matrix3 &m, const Vector3 &v)
    {
        return {
            m[0][0] * v.x + m[1][0] * v.y + m[2][0] * v.z,
            m[0][1] * v.x + m[1][1] * v.y + m[2][1] * v.z,
            m[0][2] * v.x + m[1][2] * v.y + m[2][2] * v.z,
        };
    }

    float EvalPrimitiveDistance(const CompiledPrimitive &prim, Vector3 p)
    {
        if (prim.mirrorX) {
            p.x = std::abs(p.x);
        }

        switch (prim.kind) {
        case SdfPrimitiveKind::SPHERE: {
            const Vector3 q = p - prim.center;
            return q.Length() - prim.radii.x;
        }
        case SdfPrimitiveKind::ELLIPSOID: {
            Vector3 q = p - prim.center;
            if (prim.hasRotation) {
                q = RotatePoint(prim.invRot, q);
            }
            const Vector3 r  = prim.radii;
            const Vector3 q1 = {q.x / r.x, q.y / r.y, q.z / r.z};
            const float   k0 = q1.Length();
            if (k0 < 1e-6f) {
                return -std::min({r.x, r.y, r.z});
            }
            const Vector3 q2 = {q.x / (r.x * r.x), q.y / (r.y * r.y), q.z / (r.z * r.z)};
            const float   k1 = std::max(q2.Length(), 1e-6f);
            return k0 * (k0 - 1.0f) / k1;
        }
        case SdfPrimitiveKind::CAPSULE: {
            const Vector3 pa = p - prim.pointA;
            const float   h  = std::clamp(pa.Dot(prim.ba) / prim.baDot, 0.0f, 1.0f);
            return (pa - prim.ba * h).Length() - prim.radiusA;
        }
        case SdfPrimitiveKind::ROUND_CONE: {
            const float   l2 = prim.baDot;
            const float   rr = prim.radiusA - prim.radiusB;
            const float   a2 = l2 - rr * rr;
            if (a2 <= 1e-8f) {
                // Degenerate cone collapses into the larger bounding sphere.
                const float da = (p - prim.pointA).Length() - prim.radiusA;
                const float db = (p - prim.pointB).Length() - prim.radiusB;
                return std::min(da, db);
            }
            const float   il2 = 1.0f / l2;
            const Vector3 pa  = p - prim.pointA;
            const float   y   = pa.Dot(prim.ba);
            const float   z   = y - l2;
            const Vector3 w   = pa * l2 - prim.ba * y;
            const float   x2  = w.Dot(w);
            const float   y2  = y * y * l2;
            const float   z2  = z * z * l2;
            const float   k   = (rr >= 0.0f ? 1.0f : -1.0f) * rr * rr * x2;
            if ((z >= 0.0f ? 1.0f : -1.0f) * a2 * z2 > k) {
                return std::sqrt(x2 + z2) * il2 - prim.radiusB;
            }
            if ((y >= 0.0f ? 1.0f : -1.0f) * a2 * y2 < k) {
                return std::sqrt(x2 + y2) * il2 - prim.radiusA;
            }
            return (std::sqrt(std::max(x2 * a2 * il2, 0.0f)) + y * rr) * il2 - prim.radiusA;
        }
        case SdfPrimitiveKind::BOX: {
            Vector3 q = p - prim.center;
            if (prim.hasRotation) {
                q = RotatePoint(prim.invRot, q);
            }
            const Vector3 d{
                std::abs(q.x) - prim.radii.x,
                std::abs(q.y) - prim.radii.y,
                std::abs(q.z) - prim.radii.z,
            };
            const Vector3 clamped{std::max(d.x, 0.0f), std::max(d.y, 0.0f), std::max(d.z, 0.0f)};
            return clamped.Length() + std::min(std::max({d.x, d.y, d.z}), 0.0f) - prim.roundness;
        }
        case SdfPrimitiveKind::TORUS: {
            Vector3 q = p - prim.center;
            if (prim.hasRotation) {
                q = RotatePoint(prim.invRot, q);
            }
            const float qxz = std::sqrt(q.x * q.x + q.z * q.z) - prim.radii.x;
            return std::sqrt(qxz * qxz + q.y * q.y) - prim.radii.y;
        }
        default:
            return kBigDist;
        }
    }

    float EvalFieldDistance(const std::vector<CompiledPrimitive> &prims, const Vector3 &p)
    {
        float d     = kBigDist;
        bool  hasIn = false;
        for (const auto &prim : prims) {
            if (prim.op == SdfBooleanOp::PAINT) {
                continue;
            }
            const float pd = EvalPrimitiveDistance(prim, p);
            if (!hasIn) {
                if (prim.op == SdfBooleanOp::UNION || prim.op == SdfBooleanOp::SMOOTH_UNION) {
                    d     = pd;
                    hasIn = true;
                }
                continue;
            }
            switch (prim.op) {
            case SdfBooleanOp::UNION:
                d = std::min(d, pd);
                break;
            case SdfBooleanOp::SMOOTH_UNION:
                d = SmoothMinCubic(d, pd, prim.smoothness);
                break;
            case SdfBooleanOp::SUBTRACT:
                d = std::max(d, -pd);
                break;
            case SdfBooleanOp::SMOOTH_SUBTRACT:
                d = SmoothMaxCubic(d, -pd, prim.smoothness);
                break;
            case SdfBooleanOp::INTERSECT:
                d = std::max(d, pd);
                break;
            case SdfBooleanOp::SMOOTH_INTERSECT:
                d = SmoothMaxCubic(d, pd, prim.smoothness);
                break;
            default:
                break;
            }
        }
        return d;
    }

    Vector3 EvalFieldGradient(const std::vector<CompiledPrimitive> &prims, const Vector3 &p, float eps)
    {
        const float dx = EvalFieldDistance(prims, {p.x + eps, p.y, p.z}) - EvalFieldDistance(prims, {p.x - eps, p.y, p.z});
        const float dy = EvalFieldDistance(prims, {p.x, p.y + eps, p.z}) - EvalFieldDistance(prims, {p.x, p.y - eps, p.z});
        const float dz = EvalFieldDistance(prims, {p.x, p.y, p.z + eps}) - EvalFieldDistance(prims, {p.x, p.y, p.z - eps});
        return SafeNorm({dx, dy, dz}, VEC3_Y);
    }

    uint32_t EvalMaterialSlot(const std::vector<CompiledPrimitive> &prims, const Vector3 &p)
    {
        uint32_t bestSlot = 0;
        float    bestDist = kBigDist;
        bool     found    = false;

        // Closest positive primitive owns the base material; paint volumes override in declaration order.
        for (const auto &prim : prims) {
            if (!prim.assignMaterial) {
                continue;
            }
            if (prim.op == SdfBooleanOp::UNION || prim.op == SdfBooleanOp::SMOOTH_UNION) {
                const float pd = EvalPrimitiveDistance(prim, p);
                if (!found || pd < bestDist) {
                    bestDist = pd;
                    bestSlot = prim.materialSlot;
                    found    = true;
                }
            }
        }
        for (const auto &prim : prims) {
            if (prim.op == SdfBooleanOp::PAINT && prim.assignMaterial) {
                if (EvalPrimitiveDistance(prim, p) <= 0.0f) {
                    bestSlot = prim.materialSlot;
                }
            }
        }
        return bestSlot;
    }

    // Deterministic 3D value noise + fBm for surface detail relief.
    inline uint32_t HashU32(uint32_t x)
    {
        x ^= x >> 16u;
        x *= 0x7feb352du;
        x ^= x >> 15u;
        x *= 0x846ca68bu;
        x ^= x >> 16u;
        return x;
    }

    inline float HashGrid3(int ix, int iy, int iz, uint32_t seed)
    {
        const uint32_t h = HashU32(static_cast<uint32_t>(ix) * 374761393u ^
                                   static_cast<uint32_t>(iy) * 668265263u ^
                                   static_cast<uint32_t>(iz) * 2147483647u ^ seed);
        return static_cast<float>(h & 0x00FFFFFFu) / static_cast<float>(0x00FFFFFFu) * 2.0f - 1.0f;
    }

    float ValueNoise3(const Vector3 &p, uint32_t seed)
    {
        const int   x0 = static_cast<int>(std::floor(p.x));
        const int   y0 = static_cast<int>(std::floor(p.y));
        const int   z0 = static_cast<int>(std::floor(p.z));
        const float fx = p.x - static_cast<float>(x0);
        const float fy = p.y - static_cast<float>(y0);
        const float fz = p.z - static_cast<float>(z0);
        const float ux = fx * fx * (3.0f - 2.0f * fx);
        const float uy = fy * fy * (3.0f - 2.0f * fy);
        const float uz = fz * fz * (3.0f - 2.0f * fz);

        auto Lerp = [](float a, float b, float t) { return a + (b - a) * t; };

        const float c000 = HashGrid3(x0, y0, z0, seed);
        const float c100 = HashGrid3(x0 + 1, y0, z0, seed);
        const float c010 = HashGrid3(x0, y0 + 1, z0, seed);
        const float c110 = HashGrid3(x0 + 1, y0 + 1, z0, seed);
        const float c001 = HashGrid3(x0, y0, z0 + 1, seed);
        const float c101 = HashGrid3(x0 + 1, y0, z0 + 1, seed);
        const float c011 = HashGrid3(x0, y0 + 1, z0 + 1, seed);
        const float c111 = HashGrid3(x0 + 1, y0 + 1, z0 + 1, seed);

        const float x00 = Lerp(c000, c100, ux);
        const float x10 = Lerp(c010, c110, ux);
        const float x01 = Lerp(c001, c101, ux);
        const float x11 = Lerp(c011, c111, ux);
        return Lerp(Lerp(x00, x10, uy), Lerp(x01, x11, uy), uz);
    }

    float EvalDetailOffset(const std::vector<CompiledDetail> &details, const Vector3 &p, uint32_t matSlot)
    {
        float total = 0.0f;
        for (const auto &d : details) {
            if (d.filterMaterial && d.materialSlot != matSlot) {
                continue;
            }
            float mask = 1.0f;
            if (d.useRegion) {
                const float dist = (p - d.regionCenter).Length();
                if (dist >= d.regionRadius + d.regionFalloff) {
                    continue;
                }
                if (dist > d.regionRadius) {
                    const float t = (dist - d.regionRadius) / std::max(d.regionFalloff, 1e-5f);
                    const float s = 1.0f - std::clamp(t, 0.0f, 1.0f);
                    mask          = s * s * (3.0f - 2.0f * s);
                }
            }

            Vector3 samplePos = p;
            if (d.kind == SdfDetailKind::FUR) {
                // Compress coordinates along flowAxis to stretch noise into combed hair/fur strands.
                const float along = samplePos.Dot(d.flowAxis);
                samplePos         = samplePos - d.flowAxis * (along * (1.0f - d.invFlowStretch));
            }

            float acc   = 0.0f;
            float amp   = 1.0f;
            float freq  = d.frequency;
            float norm  = 0.0f;
            for (uint32_t o = 0; o < d.octaves; ++o) {
                float n = ValueNoise3(samplePos * freq, d.seed + o * 1013u);
                if (d.kind == SdfDetailKind::RIDGED || d.kind == SdfDetailKind::FUR) {
                    n = 1.0f - 2.0f * std::abs(n);
                }
                acc += n * amp;
                norm += amp;
                amp *= 0.5f;
                freq *= 2.03f;
            }
            if (norm > 1e-6f) {
                total += (acc / norm) * d.amplitude * mask;
            }
        }
        return total;
    }

    void ExpandBoundsForPrimitive(const CompiledPrimitive &prim, Vector3 &bMin, Vector3 &bMax, bool &hasBounds)
    {
        if (prim.op != SdfBooleanOp::UNION && prim.op != SdfBooleanOp::SMOOTH_UNION) {
            return;
        }
        Vector3 lo = VEC3_ZERO;
        Vector3 hi = VEC3_ZERO;
        switch (prim.kind) {
        case SdfPrimitiveKind::SPHERE: {
            const float r = prim.radii.x;
            lo            = prim.center - Vector3{r, r, r};
            hi            = prim.center + Vector3{r, r, r};
            break;
        }
        case SdfPrimitiveKind::ELLIPSOID:
        case SdfPrimitiveKind::BOX: {
            const float maxR = prim.radii.Length() + prim.roundness;
            lo               = prim.center - Vector3{maxR, maxR, maxR};
            hi               = prim.center + Vector3{maxR, maxR, maxR};
            break;
        }
        case SdfPrimitiveKind::CAPSULE:
        case SdfPrimitiveKind::ROUND_CONE: {
            const float r = std::max(prim.radiusA, prim.radiusB);
            lo = {
                std::min(prim.pointA.x, prim.pointB.x) - r,
                std::min(prim.pointA.y, prim.pointB.y) - r,
                std::min(prim.pointA.z, prim.pointB.z) - r,
            };
            hi = {
                std::max(prim.pointA.x, prim.pointB.x) + r,
                std::max(prim.pointA.y, prim.pointB.y) + r,
                std::max(prim.pointA.z, prim.pointB.z) + r,
            };
            break;
        }
        case SdfPrimitiveKind::TORUS: {
            const float r = prim.radii.x + prim.radii.y;
            lo            = prim.center - Vector3{r, r, r};
            hi            = prim.center + Vector3{r, r, r};
            break;
        }
        default:
            return;
        }

        auto Include = [&](const Vector3 &a, const Vector3 &b) {
            if (!hasBounds) {
                bMin      = a;
                bMax      = b;
                hasBounds = true;
            } else {
                bMin.x = std::min(bMin.x, a.x);
                bMin.y = std::min(bMin.y, a.y);
                bMin.z = std::min(bMin.z, a.z);
                bMax.x = std::max(bMax.x, b.x);
                bMax.y = std::max(bMax.y, b.y);
                bMax.z = std::max(bMax.z, b.z);
            }
        };

        Include(lo, hi);
        if (prim.mirrorX) {
            Include({-hi.x, lo.y, lo.z}, {-lo.x, hi.y, hi.z});
        }
    }

} // namespace

    bool GenerateSdfSculpt(const SdfSculptDesc &desc, std::vector<SdfSculptPart> &outParts, std::string &outError)
    {
        outParts.clear();
        outError.clear();

        if (desc.primitives.empty()) {
            outError = "sdf_sculpt requires at least one primitive";
            return false;
        }
        if (desc.primitives.size() > kMaxSdfPrimitives) {
            outError = "sdf_sculpt primitive count exceeds limit";
            return false;
        }
        if (desc.details.size() > kMaxSdfDetails) {
            outError = "sdf_sculpt detail layer count exceeds limit";
            return false;
        }
        if (desc.maxVertices == 0u || desc.maxTriangles == 0u) {
            outError = "sdf_sculpt vertex/triangle budget exhausted";
            return false;
        }

        std::vector<CompiledPrimitive> prims;
        prims.reserve(desc.primitives.size());
        bool  hasPositive = false;
        float maxSmoothK  = 0.0f;

        for (const auto &src : desc.primitives) {
            if (!IsValidSdfPrimitiveKind(static_cast<uint32_t>(src.kind)) ||
                !IsValidSdfBooleanOp(static_cast<uint32_t>(src.op))) {
                outError = "sdf_sculpt primitive has invalid kind or op";
                return false;
            }
            if (!IsFiniteVec3(src.center) || !IsFiniteVec3(src.rotationDeg) || !IsFiniteVec3(src.radii) ||
                !IsFiniteVec3(src.pointA) || !IsFiniteVec3(src.pointB) || !std::isfinite(src.radiusA) ||
                !std::isfinite(src.radiusB) || !std::isfinite(src.roundness) || !std::isfinite(src.smoothness)) {
                outError = "sdf_sculpt primitive contains non-finite value";
                return false;
            }
            CompiledPrimitive cp;
            cp.kind           = src.kind;
            cp.op             = src.op;
            cp.center         = src.center;
            cp.radii          = {std::max(src.radii.x, 1e-4f), std::max(src.radii.y, 1e-4f), std::max(src.radii.z, 1e-4f)};
            cp.pointA         = src.pointA;
            cp.pointB         = src.pointB;
            cp.ba             = cp.pointB - cp.pointA;
            cp.baDot          = std::max(cp.ba.Dot(cp.ba), 1e-8f);
            cp.radiusA        = std::max(src.radiusA, 1e-4f);
            cp.radiusB        = std::max(src.radiusB, 1e-4f);
            cp.roundness      = std::max(src.roundness, 0.0f);
            cp.smoothness     = std::max(src.smoothness, 0.0f);
            cp.mirrorX        = src.mirrorX;
            cp.materialSlot   = src.materialSlot;
            cp.assignMaterial = src.assignMaterial;

            if (std::abs(src.rotationDeg.x) > 1e-4f || std::abs(src.rotationDeg.y) > 1e-4f ||
                std::abs(src.rotationDeg.z) > 1e-4f) {
                Quaternion q;
                q.FromEulerYZX(src.rotationDeg);
                const Matrix4 rot4 = q.ToMatrix();
                // Transpose of orthogonal rotation matrix is its inverse.
                Matrix3 inv;
                for (int c = 0; c < 3; ++c) {
                    for (int r = 0; r < 3; ++r) {
                        inv[c][r] = rot4[r][c];
                    }
                }
                cp.invRot      = inv;
                cp.hasRotation = true;
            }

            if (cp.op == SdfBooleanOp::UNION || cp.op == SdfBooleanOp::SMOOTH_UNION) {
                hasPositive = true;
            }
            if (cp.op == SdfBooleanOp::SMOOTH_UNION || cp.op == SdfBooleanOp::SMOOTH_SUBTRACT ||
                cp.op == SdfBooleanOp::SMOOTH_INTERSECT) {
                maxSmoothK = std::max(maxSmoothK, cp.smoothness);
            }
            prims.push_back(cp);
        }

        if (!hasPositive) {
            outError = "sdf_sculpt requires at least one union/smooth_union primitive";
            return false;
        }

        std::vector<CompiledDetail> details;
        details.reserve(desc.details.size());
        float maxDetailAmp = 0.0f;
        for (const auto &src : desc.details) {
            if (!IsValidSdfDetailKind(static_cast<uint32_t>(src.kind))) {
                outError = "sdf_sculpt detail layer has invalid kind";
                return false;
            }
            if (!std::isfinite(src.amplitude) || !std::isfinite(src.frequency) || !IsFiniteVec3(src.flowDirection) ||
                !std::isfinite(src.flowStretch) || !IsFiniteVec3(src.regionCenter) ||
                !std::isfinite(src.regionRadius) || !std::isfinite(src.regionFalloff)) {
                outError = "sdf_sculpt detail layer contains non-finite value";
                return false;
            }
            if (std::abs(src.amplitude) < 1e-6f) {
                continue;
            }
            CompiledDetail cd;
            cd.kind           = src.kind;
            cd.amplitude      = src.amplitude;
            cd.frequency      = std::max(src.frequency, 1e-3f);
            cd.octaves        = std::clamp(src.octaves, 1u, 6u);
            cd.seed           = src.seed;
            cd.flowAxis       = SafeNorm(src.flowDirection, {0.0f, -1.0f, 0.0f});
            cd.invFlowStretch = 1.0f / std::max(src.flowStretch, 1.0f);
            cd.filterMaterial = src.filterMaterial;
            cd.materialSlot   = src.materialSlot;
            cd.useRegion      = src.useRegion;
            cd.regionCenter   = src.regionCenter;
            cd.regionRadius   = std::max(src.regionRadius, 1e-4f);
            cd.regionFalloff  = std::max(src.regionFalloff, 1e-4f);
            maxDetailAmp += std::abs(cd.amplitude);
            details.push_back(cd);
        }

        Vector3 bMin = desc.boundsMin;
        Vector3 bMax = desc.boundsMax;
        if (desc.autoBounds) {
            bool hasBounds = false;
            for (const auto &cp : prims) {
                ExpandBoundsForPrimitive(cp, bMin, bMax, hasBounds);
            }
            if (!hasBounds) {
                outError = "sdf_sculpt could not determine bounds";
                return false;
            }
            const float pad = std::max(maxSmoothK * 0.6f + maxDetailAmp * 2.0f, 0.05f);
            bMin            = bMin - Vector3{pad, pad, pad};
            bMax            = bMax + Vector3{pad, pad, pad};
        } else if (!IsFiniteVec3(bMin) || !IsFiniteVec3(bMax)) {
            outError = "sdf_sculpt manual bounds must be finite";
            return false;
        }

        const Vector3 extent = bMax - bMin;
        if (!IsFiniteVec3(bMin) || !IsFiniteVec3(bMax) || !IsFiniteVec3(extent) ||
            extent.x <= 1e-5f || extent.y <= 1e-5f || extent.z <= 1e-5f) {
            outError = "sdf_sculpt bounds have invalid or zero extent";
            return false;
        }

        const uint32_t maxCells = std::clamp(desc.resolution, kMinResolution, kMaxResolution);
        const float    maxSpan  = std::max({extent.x, extent.y, extent.z});
        const float    cellSize = maxSpan / static_cast<float>(maxCells);
        if (!std::isfinite(cellSize) || cellSize <= 0.0f) {
            outError = "sdf_sculpt grid cell size is non-finite";
            return false;
        }

        // Keep voxels isotropic cubes while adding a 2-cell exterior margin so the surface never clips grid borders.
        const uint32_t cellsX = std::clamp(static_cast<uint32_t>(std::ceil(extent.x / cellSize)) + 4u, kMinResolution, kMaxResolution + 4u);
        const uint32_t cellsY = std::clamp(static_cast<uint32_t>(std::ceil(extent.y / cellSize)) + 4u, kMinResolution, kMaxResolution + 4u);
        const uint32_t cellsZ = std::clamp(static_cast<uint32_t>(std::ceil(extent.z / cellSize)) + 4u, kMinResolution, kMaxResolution + 4u);

        const Vector3 gridOrigin{
            0.5f * (bMin.x + bMax.x) - 0.5f * static_cast<float>(cellsX) * cellSize,
            0.5f * (bMin.y + bMax.y) - 0.5f * static_cast<float>(cellsY) * cellSize,
            0.5f * (bMin.z + bMax.z) - 0.5f * static_cast<float>(cellsZ) * cellSize,
        };

        const uint32_t nx = cellsX + 1u;
        const uint32_t ny = cellsY + 1u;
        const uint32_t nz = cellsZ + 1u;

        auto GridIdx = [nx, ny](uint32_t x, uint32_t y, uint32_t z) -> size_t {
            return (static_cast<size_t>(z) * ny + y) * nx + x;
        };

        std::vector<float> field(static_cast<size_t>(nx) * ny * nz, 1.0f);

        // Coarse 8x8x8 block culling avoids evaluating the SDF far from the zero isosurface.
        const float blockHalfDiag = 0.5f * cellSize * std::sqrt(3.0f) * static_cast<float>(kBlockSize) * 1.35f;
        const float blockMargin   = blockHalfDiag + maxSmoothK + 2.5f * cellSize;

        for (uint32_t bz = 0; bz < nz; bz += kBlockSize) {
            const uint32_t ez = std::min(bz + kBlockSize, nz);
            for (uint32_t by = 0; by < ny; by += kBlockSize) {
                const uint32_t ey = std::min(by + kBlockSize, ny);
                for (uint32_t bx = 0; bx < nx; bx += kBlockSize) {
                    const uint32_t ex = std::min(bx + kBlockSize, nx);
                    const Vector3  blockCenter{
                        gridOrigin.x + 0.5f * static_cast<float>(bx + ex - 1u) * cellSize,
                        gridOrigin.y + 0.5f * static_cast<float>(by + ey - 1u) * cellSize,
                        gridOrigin.z + 0.5f * static_cast<float>(bz + ez - 1u) * cellSize,
                    };
                    const float dCenter = EvalFieldDistance(prims, blockCenter);
                    if (std::abs(dCenter) > blockMargin) {
                        const float fillVal = dCenter < 0.0f ? -1.0f : 1.0f;
                        for (uint32_t z = bz; z < ez; ++z) {
                            for (uint32_t y = by; y < ey; ++y) {
                                const size_t rowBase = GridIdx(bx, y, z);
                                for (uint32_t x = bx; x < ex; ++x) {
                                    field[rowBase + (x - bx)] = fillVal;
                                }
                            }
                        }
                        continue;
                    }
                    for (uint32_t z = bz; z < ez; ++z) {
                        const float pz = gridOrigin.z + static_cast<float>(z) * cellSize;
                        for (uint32_t y = by; y < ey; ++y) {
                            const float  py      = gridOrigin.y + static_cast<float>(y) * cellSize;
                            const size_t rowBase = GridIdx(bx, y, z);
                            for (uint32_t x = bx; x < ex; ++x) {
                                const float px            = gridOrigin.x + static_cast<float>(x) * cellSize;
                                field[rowBase + (x - bx)] = EvalFieldDistance(prims, {px, py, pz});
                            }
                        }
                    }
                }
            }
        }

        // Surface Nets Phase 1: allocate one vertex per sign-changing cell at average edge crossings.
        static constexpr std::array<std::array<uint32_t, 2>, 12> kCellEdges = {{
            {{0, 1}}, {{2, 3}}, {{4, 5}}, {{6, 7}},
            {{0, 2}}, {{1, 3}}, {{4, 6}}, {{5, 7}},
            {{0, 4}}, {{1, 5}}, {{2, 6}}, {{3, 7}},
        }};
        static constexpr std::array<std::array<uint32_t, 3>, 8> kCornerOffsets = {{
            {{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}, {{1, 1, 0}},
            {{0, 0, 1}}, {{1, 0, 1}}, {{0, 1, 1}}, {{1, 1, 1}},
        }};

        auto CellIdx = [cellsX, cellsY](uint32_t x, uint32_t y, uint32_t z) -> size_t {
            return (static_cast<size_t>(z) * cellsY + y) * cellsX + x;
        };

        std::vector<int32_t> cellVertex(static_cast<size_t>(cellsX) * cellsY * cellsZ, -1);
        std::vector<Vector3> vertices;
        vertices.reserve(16384);

        for (uint32_t z = 0; z < cellsZ; ++z) {
            for (uint32_t y = 0; y < cellsY; ++y) {
                for (uint32_t x = 0; x < cellsX; ++x) {
                    float vals[8];
                    int   negCount = 0;
                    for (int c = 0; c < 8; ++c) {
                        const float v = field[GridIdx(x + kCornerOffsets[c][0], y + kCornerOffsets[c][1], z + kCornerOffsets[c][2])];
                        vals[c]       = v;
                        if (v < 0.0f) {
                            ++negCount;
                        }
                    }
                    if (negCount == 0 || negCount == 8) {
                        continue;
                    }
                    if (vertices.size() >= desc.maxVertices) {
                        outError = "sdf_sculpt vertex count exceeds budget; lower resolution";
                        return false;
                    }

                    Vector3  sum   = VEC3_ZERO;
                    uint32_t count = 0;
                    for (const auto &e : kCellEdges) {
                        const float v0 = vals[e[0]];
                        const float v1 = vals[e[1]];
                        if ((v0 < 0.0f) == (v1 < 0.0f)) {
                            continue;
                        }
                        const float denom = v0 - v1;
                        const float t     = std::abs(denom) > 1e-8f ? std::clamp(v0 / denom, 0.0f, 1.0f) : 0.5f;
                        const auto &o0    = kCornerOffsets[e[0]];
                        const auto &o1    = kCornerOffsets[e[1]];
                        sum.x += static_cast<float>(o0[0]) + t * static_cast<float>(int(o1[0]) - int(o0[0]));
                        sum.y += static_cast<float>(o0[1]) + t * static_cast<float>(int(o1[1]) - int(o0[1]));
                        sum.z += static_cast<float>(o0[2]) + t * static_cast<float>(int(o1[2]) - int(o0[2]));
                        ++count;
                    }
                    const float inv = count > 0 ? 1.0f / static_cast<float>(count) : 0.5f;
                    const Vector3 pos{
                        gridOrigin.x + (static_cast<float>(x) + sum.x * inv) * cellSize,
                        gridOrigin.y + (static_cast<float>(y) + sum.y * inv) * cellSize,
                        gridOrigin.z + (static_cast<float>(z) + sum.z * inv) * cellSize,
                    };
                    cellVertex[CellIdx(x, y, z)] = static_cast<int32_t>(vertices.size());
                    vertices.push_back(pos);
                }
            }
        }

        if (vertices.empty()) {
            outError = "sdf_sculpt produced empty surface";
            return false;
        }

        // Surface Nets Phase 2: emit one outward-oriented quad (2 triangles) per interior sign-changing grid edge.
        std::vector<uint32_t> indices;
        indices.reserve(vertices.size() * 6u);

        auto EmitQuad = [&](int32_t v0, int32_t v1, int32_t v2, int32_t v3, bool flip) -> bool {
            if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0) {
                return true;
            }
            if ((indices.size() / 3u) + 2u > desc.maxTriangles) {
                return false;
            }
            const uint32_t a = static_cast<uint32_t>(v0);
            const uint32_t b = static_cast<uint32_t>(v1);
            const uint32_t c = static_cast<uint32_t>(v2);
            const uint32_t d = static_cast<uint32_t>(v3);
            if (!flip) {
                indices.push_back(a);
                indices.push_back(b);
                indices.push_back(c);
                indices.push_back(a);
                indices.push_back(c);
                indices.push_back(d);
            } else {
                indices.push_back(a);
                indices.push_back(c);
                indices.push_back(b);
                indices.push_back(a);
                indices.push_back(d);
                indices.push_back(c);
            }
            return true;
        };

        // Interior edges [1, cells - 1] always border 4 valid cells; exterior margin keeps zero crossings inside.
        for (uint32_t z = 1; z < cellsZ; ++z) {
            for (uint32_t y = 1; y < cellsY; ++y) {
                for (uint32_t x = 1; x < cellsX; ++x) {
                    const float v0 = field[GridIdx(x, y, z)];
                    // X-aligned edge (x,y,z) -> (x+1,y,z)
                    {
                        const float vx = field[GridIdx(x + 1u, y, z)];
                        if ((v0 < 0.0f) != (vx < 0.0f)) {
                            const bool flip = !(v0 < 0.0f);
                            if (!EmitQuad(cellVertex[CellIdx(x, y - 1u, z - 1u)],
                                          cellVertex[CellIdx(x, y, z - 1u)],
                                          cellVertex[CellIdx(x, y, z)],
                                          cellVertex[CellIdx(x, y - 1u, z)],
                                          flip)) {
                                outError = "sdf_sculpt triangle count exceeds budget; lower resolution";
                                return false;
                            }
                        }
                    }
                    // Y-aligned edge (x,y,z) -> (x,y+1,z)
                    {
                        const float vy = field[GridIdx(x, y + 1u, z)];
                        if ((v0 < 0.0f) != (vy < 0.0f)) {
                            const bool flip = !(v0 < 0.0f);
                            if (!EmitQuad(cellVertex[CellIdx(x - 1u, y, z - 1u)],
                                          cellVertex[CellIdx(x - 1u, y, z)],
                                          cellVertex[CellIdx(x, y, z)],
                                          cellVertex[CellIdx(x, y, z - 1u)],
                                          flip)) {
                                outError = "sdf_sculpt triangle count exceeds budget; lower resolution";
                                return false;
                            }
                        }
                    }
                    // Z-aligned edge (x,y,z) -> (x,y,z+1)
                    {
                        const float vz = field[GridIdx(x, y, z + 1u)];
                        if ((v0 < 0.0f) != (vz < 0.0f)) {
                            const bool flip = !(v0 < 0.0f);
                            if (!EmitQuad(cellVertex[CellIdx(x - 1u, y - 1u, z)],
                                          cellVertex[CellIdx(x, y - 1u, z)],
                                          cellVertex[CellIdx(x, y, z)],
                                          cellVertex[CellIdx(x - 1u, y, z)],
                                          flip)) {
                                outError = "sdf_sculpt triangle count exceeds budget; lower resolution";
                                return false;
                            }
                        }
                    }
                }
            }
        }

        if (indices.size() < 3u) {
            outError = "sdf_sculpt produced zero triangles";
            return false;
        }

        // Phase 3-5: Optional Taubin smoothing, analytical SDF projection, and surface relief detail.
        const uint32_t smoothPasses = std::clamp(desc.smoothIterations, 0u, 20u);
        std::vector<Vector3>  accum;
        std::vector<uint32_t> counts;
        auto LaplacianStep = [&](float weight) {
            if (accum.size() != vertices.size()) {
                accum.resize(vertices.size());
                counts.resize(vertices.size());
            }
            std::fill(accum.begin(), accum.end(), VEC3_ZERO);
            std::fill(counts.begin(), counts.end(), 0u);
            for (size_t i = 0; i + 2u < indices.size(); i += 3u) {
                const uint32_t a = indices[i];
                const uint32_t b = indices[i + 1u];
                const uint32_t c = indices[i + 2u];
                accum[a] += vertices[b] + vertices[c];
                counts[a] += 2u;
                accum[b] += vertices[c] + vertices[a];
                counts[b] += 2u;
                accum[c] += vertices[a] + vertices[b];
                counts[c] += 2u;
            }
            for (size_t v = 0; v < vertices.size(); ++v) {
                if (counts[v] > 0u) {
                    const Vector3 avg = accum[v] * (1.0f / static_cast<float>(counts[v]));
                    vertices[v]       = vertices[v] + (avg - vertices[v]) * weight;
                }
            }
        };

        for (uint32_t pass = 0; pass < smoothPasses; ++pass) {
            LaplacianStep(0.50f);
            LaplacianStep(-0.53f);
        }

        if (desc.projectToSurface) {
            const float eps     = std::max(cellSize * 0.25f, 1e-4f);
            const float maxStep = cellSize * 0.65f;
            for (auto &p : vertices) {
                for (int iter = 0; iter < 2; ++iter) {
                    const float d = EvalFieldDistance(prims, p);
                    if (std::abs(d) < 1e-5f) {
                        break;
                    }
                    const Vector3 g = EvalFieldGradient(prims, p, eps);
                    p               = p - g * std::clamp(d, -maxStep, maxStep);
                }
            }
        }

        if (!details.empty()) {
            const float          eps = std::max(cellSize * 0.25f, 1e-4f);
            std::vector<Vector3> displaced(vertices.size());
            for (size_t v = 0; v < vertices.size(); ++v) {
                const Vector3 &p       = vertices[v];
                const uint32_t matSlot = EvalMaterialSlot(prims, p);
                const float    offset  = EvalDetailOffset(details, p, matSlot);
                if (std::abs(offset) > 1e-6f) {
                    const Vector3 n = EvalFieldGradient(prims, p, eps);
                    displaced[v]    = p + n * offset;
                } else {
                    displaced[v] = p;
                }
            }
            vertices.swap(displaced);
            LaplacianStep(0.15f);
        }

        // Phase 6: Partition triangles by exact surface material slot into clean GeometryStreams parts.
        std::map<uint32_t, std::vector<uint32_t>> slotTris;
        for (size_t i = 0; i + 2u < indices.size(); i += 3u) {
            const uint32_t a        = indices[i];
            const uint32_t b        = indices[i + 1u];
            const uint32_t c        = indices[i + 2u];
            const Vector3  centroid = (vertices[a] + vertices[b] + vertices[c]) * (1.0f / 3.0f);
            const uint32_t slot     = EvalMaterialSlot(prims, centroid);
            auto          &dst      = slotTris[slot];
            dst.push_back(a);
            dst.push_back(b);
            dst.push_back(c);
        }

        std::vector<int32_t> remap(vertices.size(), -1);
        outParts.reserve(slotTris.size());
        for (const auto &[slot, triList] : slotTris) {
            if (triList.empty()) {
                continue;
            }
            std::fill(remap.begin(), remap.end(), -1);
            SdfSculptPart part;
            part.materialSlot = slot;
            part.streams.indices.reserve(triList.size());
            part.streams.positions.reserve(triList.size() / 2u);

            for (const uint32_t oldIdx : triList) {
                int32_t mapped = remap[oldIdx];
                if (mapped < 0) {
                    mapped        = static_cast<int32_t>(part.streams.positions.size());
                    remap[oldIdx] = mapped;
                    part.streams.positions.push_back(vertices[oldIdx]);
                }
                part.streams.indices.push_back(static_cast<uint32_t>(mapped));
            }
            ComputeNormalsAndTangents(part.streams, true);
            GenerateBoxUVs(part.streams, 1.0f);
            outParts.push_back(std::move(part));
        }

        if (outParts.empty()) {
            outError = "sdf_sculpt produced zero mesh parts";
            return false;
        }
        return true;
    }

} // namespace sky::aurora::cook
