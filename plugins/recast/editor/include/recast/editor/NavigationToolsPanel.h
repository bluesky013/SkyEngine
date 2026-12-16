//
// Created on 2026/12/13.
//

#pragma once

#include <editor/core/command/CommandService.h>
#include <editor/ui/EditorPanelProvider.h>
#include <editor/widgets/ReflectedFormSlot.h>
#include <navigation/NaviMeshTypes.h>
#include <recast/editor/NavigationEditorService.h>

#include <cstdint>
#include <memory>
#include <string>

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::ai {

    // Reflected controls & live telemetry bound to ReflectedFormView inside the Navigation Tools dock panel.
    struct NavigationToolsControls {
        bool               debugVisible     = false;
        bool               showNavMesh      = true;
        bool               showObstacles    = true;
        bool               showOffMeshLinks = true;
        bool               showCrowdAgents  = true;
        NaviMeshExportMode exportMode       = NaviMeshExportMode::Tiled;
        std::string        saveSourcePath   = "navigation/world.navmesh";
        uint32_t           tileCount        = 0;
        uint32_t           polyCount        = 0;
        uint32_t           obstacleCount    = 0;
        uint32_t           offMeshLinkCount = 0;
        uint32_t           crowdAgentCount  = 0;
        uint64_t           navMeshRevision  = 0;
        std::string        savedAssetUuid;
        std::string        status           = "No active Navigation world";
    };

    void RegisterNavigationEditorMetadata(SerializationContext *context);

    class NavigationToolsPanelProvider final : public editor::IEditorPanelProvider {
    public:
        static constexpr const char *PANEL_ID       = "navigation.tools";
        static constexpr const char *MENU_ACTION_ID = "view.panel.navigation_tools";

        explicit NavigationToolsPanelProvider(std::shared_ptr<NavigationEditorService> service);
        ~NavigationToolsPanelProvider() override = default;

        std::string                         GetId() const override;
        std::string                         GetTitle() const override;
        std::string                         GetMenuActionId() const override;
        int                                 GetMenuOrder() const override;
        editor::CommandService             *GetCommands() override;
        std::unique_ptr<sky::ui::UIElement> CreateView(sky::ui::UITextSystem *text) override;
        void                                Tick(float delta) override;

        const NavigationToolsControls &GetControls() const
        {
            return controls;
        }
        bool ApplyControlEdits(const NavigationToolsControls &next);

    private:
        void ApplyEditsFromForm();
        void RefreshTelemetry();

        std::shared_ptr<NavigationEditorService> service;
        editor::CommandService                   panelCommands;
        NavigationToolsControls                  controls;
        NavigationToolsControls                  lastRenderedControls;
        bool                                     hasRenderedControls = false;
        editor::ReflectedFormSlot                formSlot;
    };

} // namespace sky::ai
