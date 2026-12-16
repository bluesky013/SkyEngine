//
// Created on 2026/10/30.
//

#pragma once

#include <editor/render/SceneOverlayRegistry.h>
#include <navigation/NaviMeshGenerator.h>
#include <navigation/NaviQueryTypes.h>
#include <recast/render/NavigationRenderBridge.h>

#include <cstdint>
#include <string>

namespace sky::ai {

    class NavigationEditorService final : public editor::ISceneOverlay, public std::enable_shared_from_this<NavigationEditorService> {
    public:
        NavigationEditorService();

        bool Register();
        void Unregister();
        void Deactivate();
        bool IsActive() const
        {
            return active;
        }
        void Tick();
        bool CanBuild() const;
        void RequestBuild();
        bool RequestBuildAndSave(const std::string &relativeSourcePath, NaviMeshExportMode exportMode);
        bool SaveBuiltNavMesh(const std::string &relativeSourcePath, NaviMeshExportMode exportMode, std::string &outError);
        bool ClearNavigation();

        Uuid GetLastSavedAssetUuid() const
        {
            return lastSavedAssetUuid;
        }

        bool IsDebugVisible() const
        {
            return debugVisible;
        }
        void SetDebugVisible(bool visible);
        const NaviDebugDrawOptions &GetDebugOptions() const
        {
            return debugOptions;
        }
        void SetDebugOptions(const NaviDebugDrawOptions &options);

        void SetSaveSourcePath(const std::string &path)
        {
            saveSourcePath = path;
        }
        const std::string &GetSaveSourcePath() const
        {
            return saveSourcePath;
        }
        void SetSaveExportMode(NaviMeshExportMode mode)
        {
            saveExportMode = mode;
        }
        NaviMeshExportMode GetSaveExportMode() const
        {
            return saveExportMode;
        }

        uint32_t GetDebugBuildCount() const
        {
            return debugBuildCount;
        }
        const std::string &GetError() const
        {
            return error;
        }
        const std::string &GetStatus() const
        {
            return status;
        }

        void Append(aurora::FramePacket &packet, const editor::SceneOverlayContext &context) override;
        void Retire(aurora::FramePacket &packet) override;
        void OnEvent(const aurora::RendererEvent &event) override;
        void OnRendererStopped() override;

        // Layer-specific hooks invoked by lightweight auxiliary scene overlay adapters.
        enum class OverlayLayer : uint8_t { Obstacles = 0, OffMeshLinks, CrowdAgents };
        void AppendLayer(OverlayLayer layer, aurora::FramePacket &packet, const editor::SceneOverlayContext &context);
        void RetireLayer(OverlayLayer layer, aurora::FramePacket &packet);
        void OnLayerEvent(OverlayLayer layer, const aurora::RendererEvent &event);
        void OnLayerRendererStopped(OverlayLayer layer);

    private:
        void RefreshDebugCache(World *world);
        void InvalidateDebugCache();
        NavigationRenderBridge &BridgeForLayer(OverlayLayer layer);

        CounterPtr<NaviMeshGenerator> generator;
        WorldPtr                      requestedWorld, buildWorld;
        NaviMeshData                  lastBuiltData;
        Uuid                          builtWorldId;
        bool                          hasLastBuiltData = false;
        bool                          saveAfterBuild   = false;
        std::string                   saveSourcePath   = "navigation/world.navmesh";
        NaviMeshExportMode            saveExportMode   = NaviMeshExportMode::Tiled;
        std::string                   pendingSaveSourcePath;
        NaviMeshExportMode            pendingSaveExportMode = NaviMeshExportMode::Tiled;
        std::string                   buildScenePath;
        Uuid                          lastSavedAssetUuid;

        NavigationRenderBridge        render;
        NavigationRenderBridge        obstacleRender;
        NavigationRenderBridge        linkRender;
        NavigationRenderBridge        agentRender;

        NaviDebugDrawOptions          debugOptions;
        NaviCategorizedDebugGeometry  cachedGeometry;
        Uuid                          cachedWorldId;
        uint64_t                      cachedMeshGeneration = ~uint64_t{0};
        uint64_t                      cachedRevision       = ~uint64_t{0};
        uint64_t                      cachedOptionsMask    = ~uint64_t{0};
        bool                          debugCacheValid      = false;
        uint32_t                      debugBuildCount      = 0;

        bool                          active = true, registered = false, debugVisible = false;
        std::string                   error;
        std::string                   status = "Idle";
    };

} // namespace sky::ai
