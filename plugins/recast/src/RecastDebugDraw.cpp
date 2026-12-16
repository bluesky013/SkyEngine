//
// Created by blues on 2024/10/11.
//

#include <recast/RecastDebugDraw.h>

#include <DetourNavMesh.h>

#include <cmath>

namespace sky::ai {

    namespace {
        constexpr float PI_F = 3.14159265358979323846f;

        void AppendTri(NaviDebugGeometry &out, const Vector3 &a, const Vector3 &b, const Vector3 &c, const Vector4 &color)
        {
            out.vertices.push_back({a, color});
            out.vertices.push_back({b, color});
            out.vertices.push_back({c, color});
        }

        void AppendQuad(NaviDebugGeometry &out, const Vector3 &a, const Vector3 &b, const Vector3 &c, const Vector3 &d, const Vector4 &color)
        {
            AppendTri(out, a, b, c, color);
            AppendTri(out, a, c, d, color);
        }

        void AppendCylinder(NaviDebugGeometry &out, const Vector3 &baseCenter, float radius, float height, const Vector4 &color, uint32_t segments = 12)
        {
            if (radius <= 0.f || height <= 0.f || segments < 3) {
                return;
            }
            const Vector3 topCenter = baseCenter + Vector3(0.f, height, 0.f);
            for (uint32_t i = 0; i < segments; ++i) {
                const float   a0 = 2.f * PI_F * static_cast<float>(i) / static_cast<float>(segments);
                const float   a1 = 2.f * PI_F * static_cast<float>(i + 1) / static_cast<float>(segments);
                const Vector3 b0 = baseCenter + Vector3(radius * std::cos(a0), 0.f, radius * std::sin(a0));
                const Vector3 b1 = baseCenter + Vector3(radius * std::cos(a1), 0.f, radius * std::sin(a1));
                const Vector3 t0 = b0 + Vector3(0.f, height, 0.f);
                const Vector3 t1 = b1 + Vector3(0.f, height, 0.f);
                AppendQuad(out, b0, b1, t1, t0, color);
                AppendTri(out, topCenter, t1, t0, color);
            }
        }

        void AppendBox(NaviDebugGeometry &out, const Vector3 &center, const Vector3 &half, float yRadians, const Vector4 &color)
        {
            const float c = std::cos(yRadians);
            const float s = std::sin(yRadians);
            auto        xf = [&](float lx, float ly, float lz) {
                return center + Vector3(lx * c + lz * s, ly, -lx * s + lz * c);
            };
            const Vector3 v[8] = {
                xf(-half.x, -half.y, -half.z), xf(+half.x, -half.y, -half.z), xf(+half.x, +half.y, -half.z), xf(-half.x, +half.y, -half.z),
                xf(-half.x, -half.y, +half.z), xf(+half.x, -half.y, +half.z), xf(+half.x, +half.y, +half.z), xf(-half.x, +half.y, +half.z),
            };
            AppendQuad(out, v[3], v[7], v[6], v[2], color);
            AppendQuad(out, v[0], v[1], v[5], v[4], color);
            AppendQuad(out, v[1], v[2], v[6], v[5], color);
            AppendQuad(out, v[0], v[4], v[7], v[3], color);
            AppendQuad(out, v[4], v[5], v[6], v[7], color);
            AppendQuad(out, v[0], v[3], v[2], v[1], color);
        }

        void AppendNavMeshPoly(const dtNavMesh &mesh, dtPolyRef ref, NaviDebugGeometry &out)
        {
            const dtMeshTile *tile = nullptr;
            const dtPoly     *poly = nullptr;
            if (dtStatusFailed(mesh.getTileAndPolyByRef(ref, &tile, &poly))) {
                return;
            }
            if (poly->getType() == DT_POLYTYPE_OFFMESH_CONNECTION) {
                return;
            }

            const auto          vertexColor = AreaDebugColor(poly->getArea());
            const auto          ip          = static_cast<unsigned int>(poly - tile->polys);
            const dtPolyDetail *pd          = &tile->detailMeshes[ip];

            for (int i = 0; i < pd->triCount; ++i) {
                const auto *t = &tile->detailTris[(pd->triBase + i) * 4];
                for (int j = 0; j < 3; ++j) {
                    const auto *vtx = t[j] < poly->vertCount
                                          ? &tile->verts[poly->verts[t[j]] * 3]
                                          : &tile->detailVerts[(pd->vertBase + t[j] - poly->vertCount) * 3];

                    out.vertices.push_back(NaviDebugVertex{Vector3(vtx[0], vtx[1], vtx[2]), vertexColor});
                }
            }
        }
    } // namespace

    void RecastBuildNavMeshGeometry(const dtNavMesh &navMesh, NaviDebugGeometry &out)
    {
        out.vertices.clear();

        for (int i = 0; i < navMesh.getMaxTiles(); ++i) {
            const dtMeshTile *tile = navMesh.getTile(i);
            if (tile->header == nullptr) {
                continue;
            }

            const dtPolyRef base = navMesh.getPolyRefBase(tile);
            for (int j = 0; j < tile->header->polyCount; ++j) {
                AppendNavMeshPoly(navMesh, base | static_cast<dtPolyRef>(j), out);
            }
        }
    }

    void RecastAppendObstaclesGeometry(const std::vector<RecastDebugObstacle> &obstacles, NaviDebugGeometry &out)
    {
        const Vector4 color{0.95f, 0.25f, 0.20f, 0.55f};
        for (const auto &obs : obstacles) {
            if (obs.shape == NaviObstacleShape::Cylinder) {
                AppendCylinder(out, obs.position, obs.radius, obs.height, color, 10);
            } else {
                AppendBox(out, obs.position, obs.halfExtents, obs.yRadians, color);
            }
        }
    }

    void RecastAppendOffMeshLinksGeometry(const std::vector<NaviOffMeshLink> &links, NaviDebugGeometry &out)
    {
        const Vector4 color{0.15f, 0.85f, 0.95f, 0.80f};
        for (const auto &link : links) {
            const Vector3 delta = link.end - link.start;
            Vector3       side(-delta.z, 0.f, delta.x);
            const float   len = std::sqrt(side.x * side.x + side.z * side.z);
            if (len > 1e-4f) {
                side = side * (0.12f / len);
            } else {
                side = {0.12f, 0.f, 0.f};
            }
            const Vector3 lift(0.f, 0.15f, 0.f);
            AppendQuad(out, link.start - side + lift, link.start + side + lift, link.end + side + lift, link.end - side + lift, color);
            AppendCylinder(out, link.start, std::max(link.radius * 0.5f, 0.15f), 0.35f, color, 8);
            AppendCylinder(out, link.end, std::max(link.radius * 0.5f, 0.15f), 0.35f, color, 8);
        }
    }

} // namespace sky::ai
