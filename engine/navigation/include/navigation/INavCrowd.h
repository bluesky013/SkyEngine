//
// Created on 2026/12/13.
//

#pragma once

#include <core/math/Vector3.h>

#include <cstdint>
#include <vector>

namespace sky::ai {

    class NaviMesh;

    using NaviCrowdAgentId                                = int32_t;
    inline constexpr NaviCrowdAgentId INVALID_CROWD_AGENT = -1;

    struct NaviCrowdAgentConfig {
        float   radius                = 0.5f;
        float   height                = 2.0f;
        float   maxAcceleration       = 8.0f;
        float   maxSpeed              = 3.5f;
        float   collisionQueryRange   = 6.0f;
        float   pathOptimizationRange = 15.0f;
        float   separationWeight      = 2.0f;
        uint8_t avoidanceQuality      = 2;
        bool    anticipateTurns       = true;
        bool    optimizeVisibility    = true;
        bool    optimizeTopology      = true;
        bool    obstacleAvoidance     = true;
        bool    separation            = true;
    };

    struct NaviCrowdAgentState {
        bool    active        = false;
        Vector3 position;
        Vector3 velocity;
        Vector3 desiredVelocity;
        Vector3 target;
        bool    hasTarget     = false;
        bool    reachedTarget = false;
    };

    // Backend-agnostic multi-agent local avoidance and path-following interface.
    class INavCrowd {
    public:
        virtual ~INavCrowd() = default;

        virtual bool Init(NaviMesh &mesh, uint32_t maxAgents = 128, float maxAgentRadius = 2.0f) = 0;
        virtual bool IsInitialized() const                                                      = 0;
        virtual void Reset()                                                                    = 0;
        // Monotonically increases across crowd resets/re-inits so components never alias recycled agent slots.
        virtual uint64_t GetGeneration() const
        {
            return 0;
        }

        virtual NaviCrowdAgentId AddAgent(const Vector3 &position, const NaviCrowdAgentConfig &config)       = 0;
        virtual void             RemoveAgent(NaviCrowdAgentId id)                                            = 0;
        virtual bool             UpdateAgentConfig(NaviCrowdAgentId id, const NaviCrowdAgentConfig &config)  = 0;
        virtual bool             SetMoveTarget(NaviCrowdAgentId id, const Vector3 &target)                   = 0;
        virtual void             ResetMoveTarget(NaviCrowdAgentId id)                                        = 0;
        virtual bool             SetAgentVelocity(NaviCrowdAgentId id, const Vector3 &velocity)              = 0;
        virtual bool             GetAgentState(NaviCrowdAgentId id, NaviCrowdAgentState &out) const          = 0;
        virtual void             GetAllAgentStates(std::vector<NaviCrowdAgentState> &out) const              = 0;
        virtual uint32_t         GetActiveAgentCount() const                                                 = 0;
        virtual void             Update(float deltaTime)                                                     = 0;
    };

} // namespace sky::ai
