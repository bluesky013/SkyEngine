//
// Created by blues on 2024/10/11.
//

#pragma once

#include <navigation/NaviDebugGeometry.h>
#include <navigation/NaviQueryTypes.h>

#include <vector>

class dtNavMesh;

namespace sky::ai {

    struct RecastDebugObstacle {
        NaviObstacleShape shape       = NaviObstacleShape::Cylinder;
        Vector3           position;
        Vector3           halfExtents;
        float             radius   = 0.f;
        float             height   = 0.f;
        float             yRadians = 0.f;
    };

    void RecastBuildNavMeshGeometry(const dtNavMesh &navMesh, NaviDebugGeometry &out);
    void RecastAppendObstaclesGeometry(const std::vector<RecastDebugObstacle> &obstacles, NaviDebugGeometry &out);
    void RecastAppendOffMeshLinksGeometry(const std::vector<NaviOffMeshLink> &links, NaviDebugGeometry &out);

} // namespace sky::ai
