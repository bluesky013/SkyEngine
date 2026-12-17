#pragma once

#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <particle/ParticleTypes.h>

#include <cmath>
#include <cstdint>
#include <vector>

namespace sky::particle {

    inline constexpr float kMeshPi    = 3.14159265358979323846f;
    inline constexpr float kMeshTwoPi = 6.28318530717958647692f;

    // Non-indexed procedural unit meshes (2 float4s/vertex: {pos.xyz, u}, {normal.xyz, v}).
    inline uint32_t GetPrimitiveMeshVertexCount(ParticleMeshPrimitive primitive) noexcept
    {
        switch (primitive) {
        case ParticleMeshPrimitive::CUBE: return 36u;
        case ParticleMeshPrimitive::SPHERE: return 12u * 6u * 6u; // 12 slices x 6 stacks x 2 tris x 3 verts = 432
        case ParticleMeshPrimitive::PYRAMID: return 24u;          // 8-face elongated diamond crystal shard
        case ParticleMeshPrimitive::RING_DISC: return 32u * 6u;   // 32 segments x 2 tris x 3 verts = 192
        case ParticleMeshPrimitive::ASSET:
        case ParticleMeshPrimitive::END:
        default: return 36u;
        }
    }

    inline std::vector<Vector4> BuildPrimitiveMeshVertices(ParticleMeshPrimitive primitive)
    {
        std::vector<Vector4> out;
        const auto           pushVert = [&](const Vector3 &p, const Vector3 &n, float u, float v) {
            out.push_back({p.x, p.y, p.z, u});
            out.push_back({n.x, n.y, n.z, v});
        };
        const auto pushTri = [&](const Vector3 &a, const Vector3 &b, const Vector3 &c, float ua, float va, float ub, float vb, float uc, float vc) {
            const Vector3 e1{b.x - a.x, b.y - a.y, b.z - a.z};
            const Vector3 e2{c.x - a.x, c.y - a.y, c.z - a.z};
            Vector3       n{e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x};
            const float   len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (len > 1e-6f)
                n = {n.x / len, n.y / len, n.z / len};
            else
                n = {0.f, 1.f, 0.f};
            pushVert(a, n, ua, va);
            pushVert(b, n, ub, vb);
            pushVert(c, n, uc, vc);
        };

        switch (primitive) {
        case ParticleMeshPrimitive::SPHERE: {
            constexpr uint32_t kSlices = 12u;
            constexpr uint32_t kStacks = 6u;
            out.reserve(static_cast<size_t>(kSlices) * kStacks * 12u);
            for (uint32_t st = 0u; st < kStacks; ++st) {
                const float v0  = static_cast<float>(st) / static_cast<float>(kStacks);
                const float v1  = static_cast<float>(st + 1u) / static_cast<float>(kStacks);
                const float th0 = v0 * kMeshPi;
                const float th1 = v1 * kMeshPi;
                const float s0  = std::sin(th0);
                const float c0  = std::cos(th0);
                const float s1  = std::sin(th1);
                const float c1  = std::cos(th1);
                for (uint32_t sl = 0u; sl < kSlices; ++sl) {
                    const float u0  = static_cast<float>(sl) / static_cast<float>(kSlices);
                    const float u1  = static_cast<float>(sl + 1u) / static_cast<float>(kSlices);
                    const float ph0 = u0 * kMeshTwoPi;
                    const float ph1 = u1 * kMeshTwoPi;
                    const Vector3 n00{s0 * std::cos(ph0), c0, s0 * std::sin(ph0)};
                    const Vector3 n10{s0 * std::cos(ph1), c0, s0 * std::sin(ph1)};
                    const Vector3 n01{s1 * std::cos(ph0), c1, s1 * std::sin(ph0)};
                    const Vector3 n11{s1 * std::cos(ph1), c1, s1 * std::sin(ph1)};
                    const Vector3 p00{n00.x * 0.5f, n00.y * 0.5f, n00.z * 0.5f};
                    const Vector3 p10{n10.x * 0.5f, n10.y * 0.5f, n10.z * 0.5f};
                    const Vector3 p01{n01.x * 0.5f, n01.y * 0.5f, n01.z * 0.5f};
                    const Vector3 p11{n11.x * 0.5f, n11.y * 0.5f, n11.z * 0.5f};
                    pushVert(p00, n00, u0, v0);
                    pushVert(p11, n11, u1, v1);
                    pushVert(p01, n01, u0, v1);
                    pushVert(p00, n00, u0, v0);
                    pushVert(p10, n10, u1, v0);
                    pushVert(p11, n11, u1, v1);
                }
            }
            return out;
        }
        case ParticleMeshPrimitive::PYRAMID: {
            // Elongated octahedral crystal shard along +Y (works cleanly with velocityAlign).
            out.reserve(48u);
            const Vector3 top{0.f, 0.7f, 0.f};
            const Vector3 bot{0.f, -0.45f, 0.f};
            const Vector3 ring[4] = {{0.3f, 0.f, 0.f}, {0.f, 0.f, 0.3f}, {-0.3f, 0.f, 0.f}, {0.f, 0.f, -0.3f}};
            for (uint32_t i = 0u; i < 4u; ++i) {
                const Vector3 &a = ring[i];
                const Vector3 &b = ring[(i + 1u) & 3u];
                const float    u0 = static_cast<float>(i) * 0.25f;
                const float    u1 = static_cast<float>(i + 1u) * 0.25f;
                pushTri(b, a, top, u1, 0.5f, u0, 0.5f, 0.5f * (u0 + u1), 1.f);
                pushTri(a, b, bot, u0, 0.5f, u1, 0.5f, 0.5f * (u0 + u1), 0.f);
            }
            return out;
        }
        case ParticleMeshPrimitive::RING_DISC: {
            // Annulus in XY plane facing +Z (rotation spins smoothly around Z).
            constexpr uint32_t kSegs  = 32u;
            constexpr float    kInner = 0.68f;
            constexpr float    kOuter = 1.0f;
            out.reserve(static_cast<size_t>(kSegs) * 12u);
            const Vector3 normal{0.f, 0.f, 1.f};
            for (uint32_t i = 0u; i < kSegs; ++i) {
                const float u0 = static_cast<float>(i) / static_cast<float>(kSegs);
                const float u1 = static_cast<float>(i + 1u) / static_cast<float>(kSegs);
                const float a0 = u0 * kMeshTwoPi;
                const float a1 = u1 * kMeshTwoPi;
                const float c0 = std::cos(a0);
                const float s0 = std::sin(a0);
                const float c1 = std::cos(a1);
                const float s1 = std::sin(a1);
                const Vector3 i0{c0 * kInner, s0 * kInner, 0.f};
                const Vector3 o0{c0 * kOuter, s0 * kOuter, 0.f};
                const Vector3 i1{c1 * kInner, s1 * kInner, 0.f};
                const Vector3 o1{c1 * kOuter, s1 * kOuter, 0.f};
                pushVert(i0, normal, u0, 0.f);
                pushVert(o0, normal, u0, 1.f);
                pushVert(o1, normal, u1, 1.f);
                pushVert(i0, normal, u0, 0.f);
                pushVert(o1, normal, u1, 1.f);
                pushVert(i1, normal, u1, 0.f);
            }
            return out;
        }
        case ParticleMeshPrimitive::CUBE:
        case ParticleMeshPrimitive::ASSET:
        case ParticleMeshPrimitive::END:
        default: {
            out.reserve(72u);
            const auto pushQuad = [&](const Vector3 &a, const Vector3 &b, const Vector3 &c, const Vector3 &d, const Vector3 &n) {
                pushVert(a, n, 0.f, 0.f);
                pushVert(b, n, 1.f, 0.f);
                pushVert(c, n, 1.f, 1.f);
                pushVert(a, n, 0.f, 0.f);
                pushVert(c, n, 1.f, 1.f);
                pushVert(d, n, 0.f, 1.f);
            };
            constexpr float h = 0.5f;
            pushQuad({-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h}, {0.f, 0.f, 1.f});
            pushQuad({h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h}, {0.f, 0.f, -1.f});
            pushQuad({h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h}, {1.f, 0.f, 0.f});
            pushQuad({-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h}, {-1.f, 0.f, 0.f});
            pushQuad({-h, h, h}, {h, h, h}, {h, h, -h}, {-h, h, -h}, {0.f, 1.f, 0.f});
            pushQuad({-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {-h, -h, h}, {0.f, -1.f, 0.f});
            return out;
        }
        }
    }

} // namespace sky::particle
