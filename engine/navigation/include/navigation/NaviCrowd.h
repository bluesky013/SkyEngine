//
// Created on 2026/12/15.
//

#pragma once

#include <core/math/Vector3.h>
#include <cstdint>

namespace sky::ai {

    struct NaviCrowdConfig {
        uint32_t maxAgents      = 256;
        float    maxAgentRadius = 0.6f;
    };

    struct NaviCrowdAgentDesc {
        float   radius          = 0.4f;
        float   height          = 1.8f;
        float   maxAcceleration = 8.0f;
        float   maxSpeed        = 3.5f;
        float   separationWeight = 2.0f;
        uint8_t filterIndex     = 0;
    };

    struct NaviCrowdAgentState {
        Vector3 position;
        Vector3 velocity;
        bool    active    = false;
        bool    hasTarget = false;
    };

    class INaviCrowd {
    public:
        virtual ~INaviCrowd() = default;

        virtual bool     IsValid() const                                                        = 0;
        virtual int32_t  AddAgent(const Vector3 &position, const NaviCrowdAgentDesc &desc)      = 0;
        virtual void     RemoveAgent(int32_t agentId)                                           = 0;
        virtual bool     SetAgentTarget(int32_t agentId, const Vector3 &targetPosition)         = 0;
        virtual bool     ResetAgentTarget(int32_t agentId)                                      = 0;
        virtual void     Update(float deltaSeconds)                                             = 0;
        virtual bool     GetAgentState(int32_t agentId, NaviCrowdAgentState &outState) const    = 0;
        virtual uint32_t GetActiveAgentCount() const                                            = 0;
    };

} // namespace sky::ai
