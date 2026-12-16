//
// Created on 2026/12/13.
//

#pragma once

#include <navigation/INavCrowd.h>
#include <recast/RecastNaviMesh.h>

#include <cstdint>
#include <vector>

class dtCrowd;

namespace sky::ai {

    class RecastNavCrowd final : public INavCrowd {
    public:
        RecastNavCrowd() = default;
        ~RecastNavCrowd() override;

        bool     Init(NaviMesh &mesh, uint32_t maxAgents = 128, float maxAgentRadius = 2.0f) override;
        bool     IsInitialized() const override;
        void     Reset() override;
        uint64_t GetGeneration() const override
        {
            return generation;
        }

        NaviCrowdAgentId AddAgent(const Vector3 &position, const NaviCrowdAgentConfig &config) override;
        void             RemoveAgent(NaviCrowdAgentId id) override;
        bool             UpdateAgentConfig(NaviCrowdAgentId id, const NaviCrowdAgentConfig &config) override;
        bool             SetMoveTarget(NaviCrowdAgentId id, const Vector3 &target) override;
        void             ResetMoveTarget(NaviCrowdAgentId id) override;
        bool             SetAgentVelocity(NaviCrowdAgentId id, const Vector3 &velocity) override;
        bool             GetAgentState(NaviCrowdAgentId id, NaviCrowdAgentState &out) const override;
        void             GetAllAgentStates(std::vector<NaviCrowdAgentState> &out) const override;
        uint32_t         GetActiveAgentCount() const override;
        void             Update(float deltaTime) override;

    private:
        bool IsBackingMeshAliveUnlocked() const;

        CounterPtr<RecastNaviMesh> ownerMesh;
        uint64_t                   boundGeneration = 0;
        uint64_t                   generation      = 0;
        dtCrowd                   *crowd           = nullptr;
    };

} // namespace sky::ai
