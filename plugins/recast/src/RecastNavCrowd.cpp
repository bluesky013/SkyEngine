//
// Created on 2026/12/13.
//

#include <recast/RecastNavCrowd.h>

#include <DetourCrowd.h>
#include <DetourNavMesh.h>
#include <DetourNavMeshQuery.h>

#include <algorithm>
#include <cmath>
#include <shared_mutex>

namespace sky::ai {

    namespace {
        bool IsFiniteVec3(const Vector3 &v)
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        float SanitizeMin(float value, float fallback, float minVal)
        {
            const float finite = std::isfinite(value) ? value : fallback;
            return std::max(minVal, finite);
        }

        void FillAgentParams(const NaviCrowdAgentConfig &cfg, dtCrowdAgentParams &out)
        {
            out                       = {};
            out.radius                = SanitizeMin(cfg.radius, 0.5f, 0.05f);
            out.height                = SanitizeMin(cfg.height, 2.0f, 0.1f);
            out.maxAcceleration       = SanitizeMin(cfg.maxAcceleration, 8.0f, 0.f);
            out.maxSpeed              = SanitizeMin(cfg.maxSpeed, 3.5f, 0.f);
            out.collisionQueryRange   = SanitizeMin(cfg.collisionQueryRange, 6.0f, out.radius * 2.f);
            out.pathOptimizationRange = SanitizeMin(cfg.pathOptimizationRange, 15.0f, out.collisionQueryRange);
            out.separationWeight      = SanitizeMin(cfg.separationWeight, 2.0f, 0.f);
            out.obstacleAvoidanceType = std::min<uint8_t>(cfg.avoidanceQuality, 3u);
            out.queryFilterType       = 0;
            out.updateFlags           = 0;
            if (cfg.anticipateTurns) {
                out.updateFlags |= DT_CROWD_ANTICIPATE_TURNS;
            }
            if (cfg.optimizeVisibility) {
                out.updateFlags |= DT_CROWD_OPTIMIZE_VIS;
            }
            if (cfg.optimizeTopology) {
                out.updateFlags |= DT_CROWD_OPTIMIZE_TOPO;
            }
            if (cfg.obstacleAvoidance) {
                out.updateFlags |= DT_CROWD_OBSTACLE_AVOIDANCE;
            }
            if (cfg.separation) {
                out.updateFlags |= DT_CROWD_SEPARATION;
            }
        }

        void FillAgentState(const dtCrowdAgent &agent, NaviCrowdAgentState &out)
        {
            out.active          = true;
            out.position        = Vector3(agent.npos[0], agent.npos[1], agent.npos[2]);
            out.velocity        = Vector3(agent.vel[0], agent.vel[1], agent.vel[2]);
            out.desiredVelocity = Vector3(agent.dvel[0], agent.dvel[1], agent.dvel[2]);
            out.target          = Vector3(agent.targetPos[0], agent.targetPos[1], agent.targetPos[2]);
            out.hasTarget       = agent.targetState == DT_CROWDAGENT_TARGET_VALID || agent.targetState == DT_CROWDAGENT_TARGET_REQUESTING ||
                                  agent.targetState == DT_CROWDAGENT_TARGET_WAITING_FOR_QUEUE ||
                                  agent.targetState == DT_CROWDAGENT_TARGET_WAITING_FOR_PATH;
            out.reachedTarget   = false;
            if (out.hasTarget) {
                const Vector3 diff = out.target - out.position;
                const float   dxz  = std::sqrt(diff.x * diff.x + diff.z * diff.z);
                out.reachedTarget  = dxz <= std::max(agent.params.radius * 1.25f, 0.25f) &&
                                     std::abs(diff.y) <= std::max(agent.params.height, 0.5f);
            }
        }
    } // namespace

    RecastNavCrowd::~RecastNavCrowd()
    {
        Reset();
    }

    bool RecastNavCrowd::IsBackingMeshAliveUnlocked() const
    {
        return crowd != nullptr && ownerMesh != nullptr && ownerMesh->GetNavMesh() != nullptr &&
               ownerMesh->GetMeshGeneration() == boundGeneration;
    }

    bool RecastNavCrowd::Init(NaviMesh &mesh, uint32_t maxAgents, float maxAgentRadius)
    {
        Reset();
        if (mesh.GetBackendOwner() != RecastNaviMesh::BackendOwnerTag() || maxAgents == 0 || maxAgents > 4096 ||
            !std::isfinite(maxAgentRadius) || maxAgentRadius <= 0.f) {
            return false;
        }
        auto *recastMesh = static_cast<RecastNaviMesh *>(&mesh);
        std::shared_lock<std::shared_mutex> lock(recastMesh->GetQueryMutex());
        dtNavMesh                          *native = recastMesh->GetNavMesh();
        if (native == nullptr) {
            return false;
        }

        crowd = dtAllocCrowd();
        if (crowd == nullptr) {
            return false;
        }
        if (!crowd->init(static_cast<int>(maxAgents), maxAgentRadius, native)) {
            dtFreeCrowd(crowd);
            crowd = nullptr;
            return false;
        }

        if (auto *filter = crowd->getEditableFilter(0)) {
            filter->setIncludeFlags(NAVI_FLAG_ALL);
            filter->setExcludeFlags(NAVI_FLAG_DISABLED);
        }

        // Configure 4 standard obstacle avoidance quality tiers (0=low .. 3=high).
        dtObstacleAvoidanceParams params = {};
        params.velBias                   = 0.4f;
        params.weightDesVel              = 2.0f;
        params.weightCurVel              = 0.75f;
        params.weightSide                = 0.75f;
        params.weightToi                 = 2.5f;
        params.horizTime                 = 2.5f;
        params.gridSize                  = 33;
        params.adaptiveDivs              = 5;
        params.adaptiveRings             = 2;
        params.adaptiveDepth             = 1;
        crowd->setObstacleAvoidanceParams(0, &params);

        params.adaptiveDivs  = 5;
        params.adaptiveRings = 2;
        params.adaptiveDepth = 2;
        crowd->setObstacleAvoidanceParams(1, &params);

        params.adaptiveDivs  = 7;
        params.adaptiveRings = 2;
        params.adaptiveDepth = 3;
        crowd->setObstacleAvoidanceParams(2, &params);

        params.adaptiveDivs  = 7;
        params.adaptiveRings = 3;
        params.adaptiveDepth = 3;
        crowd->setObstacleAvoidanceParams(3, &params);

        ownerMesh       = recastMesh;
        boundGeneration = recastMesh->GetMeshGeneration();
        ++generation;
        return true;
    }

    bool RecastNavCrowd::IsInitialized() const
    {
        if (!ownerMesh || crowd == nullptr) {
            return false;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        return IsBackingMeshAliveUnlocked();
    }

    void RecastNavCrowd::Reset()
    {
        if (crowd != nullptr) {
            dtFreeCrowd(crowd);
            crowd = nullptr;
            ++generation;
        }
        ownerMesh       = nullptr;
        boundGeneration = 0;
    }

    NaviCrowdAgentId RecastNavCrowd::AddAgent(const Vector3 &position, const NaviCrowdAgentConfig &config)
    {
        if (!ownerMesh || crowd == nullptr || !IsFiniteVec3(position)) {
            return INVALID_CROWD_AGENT;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked()) {
            return INVALID_CROWD_AGENT;
        }
        dtCrowdAgentParams params = {};
        FillAgentParams(config, params);
        const int idx = crowd->addAgent(position.v, &params);
        return idx >= 0 ? static_cast<NaviCrowdAgentId>(idx) : INVALID_CROWD_AGENT;
    }

    void RecastNavCrowd::RemoveAgent(NaviCrowdAgentId id)
    {
        if (!ownerMesh || crowd == nullptr || id < 0) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return;
        }
        crowd->removeAgent(id);
    }

    bool RecastNavCrowd::UpdateAgentConfig(NaviCrowdAgentId id, const NaviCrowdAgentConfig &config)
    {
        if (!ownerMesh || crowd == nullptr || id < 0) {
            return false;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return false;
        }
        const dtCrowdAgent *agent = crowd->getAgent(id);
        if (agent == nullptr || !agent->active) {
            return false;
        }
        dtCrowdAgentParams params = {};
        FillAgentParams(config, params);
        crowd->updateAgentParameters(id, &params);
        return true;
    }

    bool RecastNavCrowd::SetMoveTarget(NaviCrowdAgentId id, const Vector3 &target)
    {
        if (!ownerMesh || crowd == nullptr || id < 0 || !IsFiniteVec3(target)) {
            return false;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return false;
        }
        const dtCrowdAgent *agent = crowd->getAgent(id);
        if (agent == nullptr || !agent->active) {
            return false;
        }
        const dtNavMeshQuery *query  = crowd->getNavMeshQuery();
        const dtQueryFilter  *filter = crowd->getFilter(0);
        if (query == nullptr || filter == nullptr) {
            return false;
        }
        dtPolyRef targetRef = 0;
        Vector3   nearest;
        const float ext[3] = {5.f, 5.f, 5.f};
        if (dtStatusFailed(query->findNearestPoly(target.v, ext, filter, &targetRef, nearest.v)) || targetRef == 0) {
            return false;
        }
        return crowd->requestMoveTarget(id, targetRef, nearest.v);
    }

    void RecastNavCrowd::ResetMoveTarget(NaviCrowdAgentId id)
    {
        if (!ownerMesh || crowd == nullptr || id < 0) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return;
        }
        crowd->resetMoveTarget(id);
    }

    bool RecastNavCrowd::SetAgentVelocity(NaviCrowdAgentId id, const Vector3 &velocity)
    {
        if (!ownerMesh || crowd == nullptr || id < 0 || !IsFiniteVec3(velocity)) {
            return false;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return false;
        }
        const dtCrowdAgent *agent = crowd->getAgent(id);
        if (agent == nullptr || !agent->active) {
            return false;
        }
        return crowd->requestMoveVelocity(id, velocity.v);
    }

    bool RecastNavCrowd::GetAgentState(NaviCrowdAgentId id, NaviCrowdAgentState &out) const
    {
        out = {};
        if (!ownerMesh || crowd == nullptr || id < 0) {
            return false;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked() || id >= crowd->getAgentCount()) {
            return false;
        }
        const dtCrowdAgent *agent = crowd->getAgent(id);
        if (agent == nullptr || !agent->active) {
            return false;
        }
        FillAgentState(*agent, out);
        return true;
    }

    void RecastNavCrowd::GetAllAgentStates(std::vector<NaviCrowdAgentState> &out) const
    {
        out.clear();
        if (!ownerMesh || crowd == nullptr) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked()) {
            return;
        }
        const int count = crowd->getAgentCount();
        for (int i = 0; i < count; ++i) {
            const dtCrowdAgent *agent = crowd->getAgent(i);
            if (agent == nullptr || !agent->active) {
                continue;
            }
            NaviCrowdAgentState state;
            FillAgentState(*agent, state);
            out.push_back(state);
        }
    }

    uint32_t RecastNavCrowd::GetActiveAgentCount() const
    {
        if (!ownerMesh || crowd == nullptr) {
            return 0;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked()) {
            return 0;
        }
        uint32_t  active = 0;
        const int count  = crowd->getAgentCount();
        for (int i = 0; i < count; ++i) {
            const dtCrowdAgent *agent = crowd->getAgent(i);
            if (agent != nullptr && agent->active) {
                ++active;
            }
        }
        return active;
    }

    void RecastNavCrowd::Update(float deltaTime)
    {
        if (!ownerMesh || crowd == nullptr || !std::isfinite(deltaTime) || deltaTime <= 0.f) {
            return;
        }
        std::shared_lock<std::shared_mutex> lock(ownerMesh->GetQueryMutex());
        if (!IsBackingMeshAliveUnlocked()) {
            return;
        }
        crowd->update(std::min(deltaTime, 0.2f), nullptr);
    }

} // namespace sky::ai
