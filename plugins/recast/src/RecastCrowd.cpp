//
// Created on 2026/12/15.
//

#include <recast/RecastCrowd.h>

#include <DetourCrowd.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <cmath>

namespace sky::ai {

    RecastCrowd::~RecastCrowd()
    {
        Shutdown();
    }

    bool RecastCrowd::Init(const RecastNaviMesh &mesh, const NaviCrowdConfig &config)
    {
        Shutdown();
        dtNavMesh *nativeMesh = mesh.GetNavMesh();
        if (nativeMesh == nullptr || config.maxAgents == 0 || !std::isfinite(config.maxAgentRadius) || config.maxAgentRadius <= 0.f) {
            return false;
        }
        crowd = dtAllocCrowd();
        if (crowd == nullptr) {
            return false;
        }
        if (!crowd->init(static_cast<int>(config.maxAgents), config.maxAgentRadius, nativeMesh)) {
            dtFreeCrowd(crowd);
            crowd = nullptr;
            return false;
        }
        dtObstacleAvoidanceParams params;
        params.velBias       = 0.4f;
        params.weightDesVel  = 2.0f;
        params.weightCurVel  = 0.75f;
        params.weightSide    = 0.75f;
        params.weightToi     = 2.5f;
        params.horizTime     = 2.5f;
        params.gridSize      = 33;
        params.adaptiveDivs  = 7;
        params.adaptiveRings = 2;
        params.adaptiveDepth = 5;
        crowd->setObstacleAvoidanceParams(0, &params);
        maxAgents = config.maxAgents;
        return true;
    }

    void RecastCrowd::Shutdown()
    {
        if (crowd != nullptr) {
            dtFreeCrowd(crowd);
            crowd = nullptr;
        }
        maxAgents = 0;
    }

    int32_t RecastCrowd::AddAgent(const Vector3 &position, const NaviCrowdAgentDesc &desc)
    {
        if (crowd == nullptr || !std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
            desc.radius <= 0.f || desc.height <= 0.f || desc.maxSpeed <= 0.f) {
            return -1;
        }
        dtCrowdAgentParams ap{};
        ap.radius                = desc.radius;
        ap.height                = desc.height;
        ap.maxAcceleration       = desc.maxAcceleration;
        ap.maxSpeed              = desc.maxSpeed;
        ap.collisionQueryRange   = desc.radius * 12.0f;
        ap.pathOptimizationRange = desc.radius * 30.0f;
        ap.separationWeight      = desc.separationWeight;
        ap.obstacleAvoidanceType = 0;
        ap.queryFilterType       = desc.filterIndex;
        ap.updateFlags           = DT_CROWD_ANTICIPATE_TURNS | DT_CROWD_OPTIMIZE_VIS | DT_CROWD_OPTIMIZE_TOPO | DT_CROWD_OBSTACLE_AVOIDANCE |
                                   DT_CROWD_SEPARATION;
        const float pos[3] = {position.x, position.y, position.z};
        return crowd->addAgent(pos, &ap);
    }

    void RecastCrowd::RemoveAgent(int32_t agentId)
    {
        if (crowd != nullptr && agentId >= 0 && static_cast<uint32_t>(agentId) < maxAgents) {
            crowd->removeAgent(agentId);
        }
    }

    bool RecastCrowd::SetAgentTarget(int32_t agentId, const Vector3 &targetPosition)
    {
        if (crowd == nullptr || agentId < 0 || static_cast<uint32_t>(agentId) >= maxAgents) {
            return false;
        }
        const dtNavMeshQuery *navQuery = crowd->getNavMeshQuery();
        const dtQueryFilter  *filter   = crowd->getFilter(0);
        if (navQuery == nullptr || filter == nullptr) {
            return false;
        }
        const float target[3] = {targetPosition.x, targetPosition.y, targetPosition.z};
        const float ext[3]    = {queryExtent.x, queryExtent.y, queryExtent.z};
        dtPolyRef   targetRef = 0;
        float       nearest[3]{};
        if (dtStatusFailed(navQuery->findNearestPoly(target, ext, filter, &targetRef, nearest)) || targetRef == 0) {
            return false;
        }
        return crowd->requestMoveTarget(agentId, targetRef, nearest);
    }

    bool RecastCrowd::ResetAgentTarget(int32_t agentId)
    {
        if (crowd == nullptr || agentId < 0 || static_cast<uint32_t>(agentId) >= maxAgents) {
            return false;
        }
        return crowd->resetMoveTarget(agentId);
    }

    void RecastCrowd::Update(float deltaSeconds)
    {
        if (crowd != nullptr && std::isfinite(deltaSeconds) && deltaSeconds > 0.f) {
            crowd->update(deltaSeconds, nullptr);
        }
    }

    bool RecastCrowd::GetAgentState(int32_t agentId, NaviCrowdAgentState &outState) const
    {
        if (crowd == nullptr || agentId < 0 || static_cast<uint32_t>(agentId) >= maxAgents) {
            return false;
        }
        const dtCrowdAgent *ag = crowd->getAgent(agentId);
        if (ag == nullptr || !ag->active) {
            return false;
        }
        outState.position  = {ag->npos[0], ag->npos[1], ag->npos[2]};
        outState.velocity  = {ag->vel[0], ag->vel[1], ag->vel[2]};
        outState.active    = true;
        outState.hasTarget = ag->targetState == DT_CROWDAGENT_TARGET_VALID || ag->targetState == DT_CROWDAGENT_TARGET_REQUESTING;
        return true;
    }

    uint32_t RecastCrowd::GetActiveAgentCount() const
    {
        if (crowd == nullptr) {
            return 0;
        }
        uint32_t count = 0;
        for (int i = 0; i < crowd->getAgentCount(); ++i) {
            const dtCrowdAgent *ag = crowd->getAgent(i);
            if (ag != nullptr && ag->active) {
                ++count;
            }
        }
        return count;
    }

} // namespace sky::ai
