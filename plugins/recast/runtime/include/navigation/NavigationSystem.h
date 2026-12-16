//
// Created on 2026/10/30.
//

#pragma once

#include <navigation/INavigationSystem.h>
#include <recast/NavigationSubSystemConfig.h>

#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace sky::ai {
    class NavigationSystem final : public INavigationSystem {
    public:
        NavigationSystem() = default;
        ~NavigationSystem() override;
        bool                        Init(const NavigationSubSystemConfig &config, std::string &error);
        const CounterPtr<NaviMesh> &GetNaviMesh() const override
        {
            return naviMesh;
        }
        void OnNavMeshChanged() override;
        void OnNavMeshTilesChanged() override;
        bool SetupStreaming(const NaviMeshData &data) override;
        void SetStreamingEnabled(bool enable) override
        {
            streamingEnabled = enable;
        }
        void SetStreamingFocus(const Vector3 &position) override
        {
            focus = position;
        }
        bool SetStreamingRadii(float load, float unload) override;
        void SetLoadBudget(uint32_t count) override
        {
            loadBudgetPerTick = count;
        }
        uint32_t GetLoadedTileCount() const override
        {
            return static_cast<uint32_t>(loadedTiles.size());
        }
        uint32_t                                    GetPendingLoadCount() const override;
        void                                        AddGeometryProvider(INaviGeometryProvider *provider) override;
        void                                        RemoveGeometryProvider(INaviGeometryProvider *provider) override;
        const std::vector<INaviGeometryProvider *> &GetGeometryProviders() const override
        {
            return geometryProviders;
        }
        NaviPathQueryTaskPtr RequestPath(const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter) override;
        NaviPathQueryTaskPtr
        RequestPath(const Vector3 &start, const Vector3 &end, const NaviQueryFilterPtr &filter, const NaviPathQueryParam &param) override;
        void                 CancelPath(const NaviPathQueryTaskPtr &task) override;
        void                 SetQueryBudget(uint32_t count) override
        {
            queryBudget = count;
        }
        uint32_t GetActiveQueryCount() const override
        {
            return static_cast<uint32_t>(std::ranges::count_if(activeQueries, [](const auto &task) { return !task->IsFinished(); }));
        }

        NaviModifierId                  AddModifierVolume(const NaviModifierVolume &volume) override;
        bool                            UpdateModifierVolume(NaviModifierId id, const NaviModifierVolume &volume) override;
        void                            RemoveModifierVolume(NaviModifierId id) override;
        std::vector<NaviModifierVolume> GetModifierVolumes() const override;

        NaviOffMeshLinkId            AddOffMeshLink(const NaviOffMeshLink &link) override;
        bool                         UpdateOffMeshLink(NaviOffMeshLinkId id, const NaviOffMeshLink &link) override;
        void                         RemoveOffMeshLink(NaviOffMeshLinkId id) override;
        std::vector<NaviOffMeshLink> GetOffMeshLinks() const override;

        INavCrowd       *GetCrowd() override;
        const INavCrowd *GetCrowd() const override;

        NaviMeshStats GetStats() const override;

    private:
        void   OnAttachToWorld(World &world) override;
        void   OnDetachFromWorld(World &world) override;
        void   OnWorldReset(World &world) override;
        void   Tick(float time) override;
        void   CancelQueries();
        void   UpdateStreaming();
        void   SyncOffMeshLinksToMesh();
        void   EnsureCrowd();
        double TileDistanceSquared(uint64_t key) const;
        struct TileRetry {
            uint32_t failures       = 0;
            uint32_t ticksRemaining = 0;
            bool     needsRemoval   = false;
        };
        void RetryTile(uint64_t key, TileRetry &retry, bool needsRemoval);

        CounterPtr<NaviMesh>                                           naviMesh;
        std::unique_ptr<INavCrowd>                                     crowd;
        NaviAgentConfig                                                agent;
        NaviMeshResolution                                             resolution;
        AABB                                                           buildBounds            = {{-50.f, -50.f, -50.f}, {50.f, 50.f, 50.f}};
        float                                                          maxSimplificationError = NaviDefaults::MAX_SIMPLIFICATION_ERROR;
        uint32_t                                                       maxTiles               = NaviDefaults::MAX_TILES;
        NaviMeshBuildParams                                            buildParams;
        bool                                                           hasParams        = false;
        bool                                                           streamingEnabled = false;
        std::unordered_map<uint64_t, std::vector<NaviMeshTilePayload>> availableTiles;
        std::unordered_set<uint64_t>                                   loadedTiles;
        std::unordered_map<uint64_t, TileRetry>                        tileRetries;
        Vector3                                                        focus;
        float                                                          loadRadius        = NaviDefaults::STREAMING_LOAD_RADIUS;
        float                                                          unloadRadius      = NaviDefaults::STREAMING_UNLOAD_RADIUS;
        uint32_t                                                       loadBudgetPerTick = NaviDefaults::STREAMING_LOAD_BUDGET;
        std::vector<NaviPathQueryTaskPtr>                              activeQueries;
        uint32_t                                                       queryBudget = NaviDefaults::QUERY_BUDGET;
        std::vector<INaviGeometryProvider *>                           geometryProviders;
        NaviModifierId                                                 nextModifierId = 1;
        std::unordered_map<NaviModifierId, NaviModifierVolume>         modifierVolumes;
        NaviOffMeshLinkId                                              nextOffMeshLinkId = 1;
        std::vector<NaviOffMeshLink>                                   assetOffMeshLinks;
        std::unordered_map<NaviOffMeshLinkId, NaviOffMeshLink>         offMeshLinks;
    };
} // namespace sky::ai
