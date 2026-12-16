//
// Created by blues on 2024/9/1.
//

#include <navigation/NaviMesh.h>
#include <navigation/NaviPath.h>

namespace sky::ai {

    void NaviMesh::AttachToWorld(World &world, INavigationSystem *system)
    {
        navSystem = system;
        OnAttachToWorld(world);
    }

    void NaviMesh::DetachFromWorld(World &world)
    {
        OnDetachFromWorld(world);
        navSystem = nullptr;
    }

    NaviQueryResult
    NaviMesh::FindPath(const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter, const NaviPathQueryParam &param) const
    {
        NaviPath path;
        return QueryPath(start, end, filter, param, path);
    }

    NaviQueryResult
    NaviMesh::FindNearestPoint(const Vector3 &, const Vector3 &, const NaviQueryFilterPtr &, NaviPointHit &out) const
    {
        out = {};
        return NaviQueryResult::FAILED;
    }

    NaviQueryResult NaviMesh::Raycast(
        const Vector3 &, const Vector3 &, const Vector3 &, const NaviQueryFilterPtr &, NaviRaycastHit &out) const
    {
        out = {};
        return NaviQueryResult::FAILED;
    }

    NaviQueryResult NaviMesh::FindRandomPoint(const NaviQueryFilterPtr &, NaviPointHit &out) const
    {
        out = {};
        return NaviQueryResult::FAILED;
    }

    NaviQueryResult NaviMesh::FindRandomPointAroundCircle(
        const Vector3 &, float, const Vector3 &, const NaviQueryFilterPtr &, NaviPointHit &out) const
    {
        out = {};
        return NaviQueryResult::FAILED;
    }

    NaviObstacleId NaviMesh::AddCylinderObstacle(const Vector3 &, float, float)
    {
        return INVALID_NAVI_OBSTACLE;
    }

    NaviObstacleId NaviMesh::AddBoxObstacle(const Vector3 &, const Vector3 &, float)
    {
        return INVALID_NAVI_OBSTACLE;
    }

    bool NaviMesh::RemoveObstacle(NaviObstacleId)
    {
        return false;
    }

    bool NaviMesh::UpdateObstacles(uint32_t)
    {
        return false;
    }

    uint32_t NaviMesh::GetObstacleCount() const
    {
        return 0;
    }

    void NaviMesh::SetOffMeshLinks(const std::vector<NaviOffMeshLink> &links)
    {
        offMeshLinks = links;
        BumpRevision();
    }

    const std::vector<NaviOffMeshLink> &NaviMesh::GetOffMeshLinks() const
    {
        return offMeshLinks;
    }

    NaviMeshStats NaviMesh::GetStats() const
    {
        NaviMeshStats stats;
        stats.offMeshLinkCount = static_cast<uint32_t>(offMeshLinks.size());
        stats.revision         = GetRevision();
        return stats;
    }

    void NaviMesh::BuildDebugGeometry(NaviDebugGeometry &out, const NaviDebugDrawOptions &options) const
    {
        if (!options.showNavMesh) {
            out.vertices.clear();
            return;
        }
        BuildDebugGeometry(out);
    }

    void NaviMesh::BuildCategorizedDebugGeometry(NaviCategorizedDebugGeometry &out, const NaviDebugDrawOptions &options) const
    {
        out = {};
        if (options.showNavMesh) {
            BuildDebugGeometry(out.navMesh);
        }
    }

} // namespace sky::ai
