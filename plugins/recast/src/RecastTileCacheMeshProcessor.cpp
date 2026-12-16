//
// Created by blues on 2024/10/29.
//

#include <recast/RecastTileCacheMeshProcessor.h>

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourTileCacheBuilder.h>

#include <algorithm>
#include <cmath>

namespace sky::ai {

    namespace {
        bool PointInTileXZ(const Vector3 &p, const float *bmin, const float *bmax, float pad)
        {
            return p.x >= bmin[0] - pad && p.x <= bmax[0] + pad && p.z >= bmin[2] - pad && p.z <= bmax[2] + pad &&
                   p.y >= bmin[1] - pad - 2.f && p.y <= bmax[1] + pad + 2.f;
        }
    } // namespace

    void RecastTileCacheMeshProcessor::process(struct dtNavMeshCreateParams *params, uint8_t *polyAreas, uint16_t *polyFlags)
    {
        for (int i = 0; i < params->polyCount; ++i) {
            if (polyAreas[i] == DT_TILECACHE_WALKABLE_AREA) {
                polyAreas[i] = static_cast<uint8_t>(NaviAreaType::Ground);
                polyFlags[i] = NAVI_FLAG_WALK;
            } else if (polyAreas[i] < static_cast<uint8_t>(NaviAreaType::END)) {
                polyFlags[i] = DefaultPolyFlagsForArea(static_cast<NaviAreaType>(polyAreas[i]));
            } else {
                polyFlags[i] = NAVI_FLAG_WALK;
            }
        }

        scratchVerts.clear();
        scratchRad.clear();
        scratchDir.clear();
        scratchAreas.clear();
        scratchFlags.clear();
        scratchUserIds.clear();

        if (!offMeshLinks.empty()) {
            for (const auto &link : offMeshLinks) {
                if (!std::isfinite(link.radius) || link.radius <= 0.f || !IsValidNaviArea(link.area) ||
                    link.area == NaviAreaType::Blocked || !std::isfinite(link.start.x) || !std::isfinite(link.start.y) ||
                    !std::isfinite(link.start.z) || !std::isfinite(link.end.x) || !std::isfinite(link.end.y) ||
                    !std::isfinite(link.end.z)) {
                    continue;
                }
                if (!PointInTileXZ(link.start, params->bmin, params->bmax, link.radius)) {
                    continue;
                }
                scratchVerts.push_back(link.start.x);
                scratchVerts.push_back(link.start.y);
                scratchVerts.push_back(link.start.z);
                scratchVerts.push_back(link.end.x);
                scratchVerts.push_back(link.end.y);
                scratchVerts.push_back(link.end.z);
                scratchRad.push_back(link.radius);
                scratchDir.push_back(link.bidirectional ? DT_OFFMESH_CON_BIDIR : 0);
                scratchAreas.push_back(static_cast<uint8_t>(link.area));
                scratchFlags.push_back(link.flags != 0 ? link.flags : DefaultPolyFlagsForArea(link.area));
                scratchUserIds.push_back(link.userId);
            }
        }

        if (!scratchRad.empty()) {
            params->offMeshConVerts  = scratchVerts.data();
            params->offMeshConRad    = scratchRad.data();
            params->offMeshConDir    = scratchDir.data();
            params->offMeshConAreas  = scratchAreas.data();
            params->offMeshConFlags  = scratchFlags.data();
            params->offMeshConUserID = scratchUserIds.data();
            params->offMeshConCount  = static_cast<int>(scratchRad.size());
        } else {
            params->offMeshConVerts  = nullptr;
            params->offMeshConRad    = nullptr;
            params->offMeshConDir    = nullptr;
            params->offMeshConAreas  = nullptr;
            params->offMeshConFlags  = nullptr;
            params->offMeshConUserID = nullptr;
            params->offMeshConCount  = 0;
        }
    }

} // namespace sky::ai
