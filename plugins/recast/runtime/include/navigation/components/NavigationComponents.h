//
// Created on 2026/12/13.
//

#pragma once

#include <framework/world/Component.h>
#include <navigation/INavCrowd.h>
#include <navigation/INavigationSystem.h>
#include <navigation/NavigationComponentData.h>

#include <string>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::ai {

    class NavObstacleComponent final : public ComponentAdaptor<NavObstacleData> {
    public:
        NavObstacleComponent()           = default;
        ~NavObstacleComponent() override = default;

        COMPONENT_RUNTIME_INFO(NavObstacleComponent)
        static void Reflect(SerializationContext *context);

        const NavObstacleData &GetObstacleData() const { return data; }
        bool                   SetObstacleData(const NavObstacleData &value);
        NaviObstacleId         GetObstacleId() const { return obstacleId; }

        void LoadJson(JsonInputArchive &archive) override;

    private:
        bool               TryAttachToWorld(std::string &error) override;
        void               OnDetachFromWorld() override;
        void               OnDataChanged(std::string_view fieldName) override;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::Tick;
        }
        void               Tick(float time) override;
        INavigationSystem *GetNavigationSystem() const;
        void               SyncObstacle(bool forceRecreate);
        void               RemoveActiveObstacle();

        NaviObstacleId obstacleId          = INVALID_NAVI_OBSTACLE;
        uint64_t       boundMeshGeneration = 0;
        Vector3        lastPos;
        Vector3        lastScale           = VEC3_ONE;
        float          lastYaw             = 0.f;
        bool           dirty               = false;
    };

    class NavModifierVolumeComponent final : public ComponentAdaptor<NavModifierVolumeData> {
    public:
        NavModifierVolumeComponent()           = default;
        ~NavModifierVolumeComponent() override = default;

        COMPONENT_RUNTIME_INFO(NavModifierVolumeComponent)
        static void Reflect(SerializationContext *context);

        const NavModifierVolumeData &GetModifierData() const { return data; }
        bool                         SetModifierData(const NavModifierVolumeData &value);
        NaviModifierId               GetModifierId() const { return modifierId; }

        void LoadJson(JsonInputArchive &archive) override;

    private:
        bool               TryAttachToWorld(std::string &error) override;
        void               OnDetachFromWorld() override;
        void               OnDataChanged(std::string_view fieldName) override;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::Tick;
        }
        void               Tick(float time) override;
        INavigationSystem *GetNavigationSystem() const;
        NaviModifierVolume ComputeWorldVolume() const;

        NaviModifierId modifierId = INVALID_NAVI_MODIFIER;
        AABB           lastBounds;
        bool           dirty = false;
    };

    class NavOffMeshLinkComponent final : public ComponentAdaptor<NavOffMeshLinkData> {
    public:
        NavOffMeshLinkComponent()           = default;
        ~NavOffMeshLinkComponent() override = default;

        COMPONENT_RUNTIME_INFO(NavOffMeshLinkComponent)
        static void Reflect(SerializationContext *context);

        const NavOffMeshLinkData &GetOffMeshLinkData() const { return data; }
        bool                      SetOffMeshLinkData(const NavOffMeshLinkData &value);
        NaviOffMeshLinkId         GetOffMeshLinkId() const { return linkId; }

        void LoadJson(JsonInputArchive &archive) override;

    private:
        bool               TryAttachToWorld(std::string &error) override;
        void               OnDetachFromWorld() override;
        void               OnDataChanged(std::string_view fieldName) override;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::Tick;
        }
        void               Tick(float time) override;
        INavigationSystem *GetNavigationSystem() const;
        NaviOffMeshLink    ComputeWorldLink() const;

        NaviOffMeshLinkId linkId = INVALID_NAVI_OFFMESH_LINK;
        Vector3           lastStart;
        Vector3           lastEnd;
        bool              dirty = false;
    };

    class NavAgentComponent final : public ComponentAdaptor<NavAgentData> {
    public:
        NavAgentComponent()           = default;
        ~NavAgentComponent() override = default;

        COMPONENT_RUNTIME_INFO(NavAgentComponent)
        static void Reflect(SerializationContext *context);

        const NavAgentData &GetAgentData() const { return data; }
        bool                SetAgentData(const NavAgentData &value);

        bool             SetMoveTarget(const Vector3 &target);
        void             Stop();
        Vector3          GetVelocity() const;
        bool             HasReachedTarget() const;
        NaviCrowdAgentId GetCrowdAgentId() const { return agentId; }

        void LoadJson(JsonInputArchive &archive) override;

    private:
        bool               TryAttachToWorld(std::string &error) override;
        void               OnDetachFromWorld() override;
        void               OnDataChanged(std::string_view fieldName) override;
        ComponentTickFlags GetTickFlags() const override
        {
            return ComponentTickFlags::All;
        }
        void                 Tick(float time) override;
        void                 PostTick(float time) override;
        INavigationSystem   *GetNavigationSystem() const;
        void                 EnsureRegistered();
        NaviCrowdAgentConfig MakeCrowdConfig() const;

        NaviCrowdAgentId agentId              = INVALID_CROWD_AGENT;
        uint64_t         boundCrowdGeneration = 0;
        bool             pendingTargetApply   = false;
        bool             pendingStop          = false;
        bool             configDirty          = false;
    };

    void RegisterNavigationComponents(SerializationContext *context);

} // namespace sky::ai
