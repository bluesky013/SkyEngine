//
// Created on 2026/12/15.
//

#pragma once

#include <navigation/NaviCrowd.h>
#include <recast/RecastNaviMesh.h>

class dtCrowd;

namespace sky::ai {

    class RecastCrowd final : public INaviCrowd {
    public:
        RecastCrowd() = default;
        ~RecastCrowd() override;

        RecastCrowd(const RecastCrowd &)            = delete;
        RecastCrowd &operator=(const RecastCrowd &) = delete;

        bool Init(const RecastNaviMesh &mesh, const NaviCrowdConfig &config = {});
        void Shutdown();

        bool     IsValid() const override { return crowd != nullptr; }
        int32_t  AddAgent(const Vector3 &position, const NaviCrowdAgentDesc &desc) override;
        void     RemoveAgent(int32_t agentId) override;
        bool     SetAgentTarget(int32_t agentId, const Vector3 &targetPosition) override;
        bool     ResetAgentTarget(int32_t agentId) override;
        void     Update(float deltaSeconds) override;
        bool     GetAgentState(int32_t agentId, NaviCrowdAgentState &outState) const override;
        uint32_t GetActiveAgentCount() const override;

    private:
        dtCrowd *crowd       = nullptr;
        uint32_t maxAgents   = 0;
        Vector3  queryExtent = {2.0f, 4.0f, 2.0f};
    };

} // namespace sky::ai
