//
// Created on 2026/12/13.
//

#include <recast/editor/NavigationToolsPanel.h>

#include <core/profile/Profiler.h>
#include <editor/core/document/EditorWorldContext.h>
#include <framework/serialization/Any.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/serialization/SerializationContext.h>
#include <navigation/INavigationSystem.h>

#include <string_view>

namespace sky::ai {
    namespace {
        bool SameToolsControls(const NavigationToolsControls &a, const NavigationToolsControls &b)
        {
            return a.debugVisible == b.debugVisible && a.showNavMesh == b.showNavMesh && a.showObstacles == b.showObstacles &&
                   a.showOffMeshLinks == b.showOffMeshLinks && a.showCrowdAgents == b.showCrowdAgents &&
                   a.exportMode == b.exportMode && a.saveSourcePath == b.saveSourcePath && a.tileCount == b.tileCount &&
                   a.polyCount == b.polyCount && a.obstacleCount == b.obstacleCount && a.offMeshLinkCount == b.offMeshLinkCount &&
                   a.crowdAgentCount == b.crowdAgentCount && a.navMeshRevision == b.navMeshRevision &&
                   a.savedAssetUuid == b.savedAssetUuid && a.status == b.status;
        }
    } // namespace

    void RegisterNavigationEditorMetadata(SerializationContext *context)
    {
        constexpr auto label    = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto tooltip  = static_cast<uint32_t>(CommonPropertyKey::TOOLTIP);
        constexpr auto order    = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        constexpr auto readOnly = static_cast<uint32_t>(CommonPropertyKey::READONLY);

        context->Register<NavigationToolsControls>("NavigationToolsControls")
            .Member<&NavigationToolsControls::debugVisible>("debugVisible")
            .Property(label, Any(std::string_view("Show Debug Overlay")))
            .Property(order, Any(0))
            .Member<&NavigationToolsControls::showNavMesh>("showNavMesh")
            .Property(label, Any(std::string_view("Show Walkable Mesh")))
            .Property(order, Any(1))
            .Member<&NavigationToolsControls::showObstacles>("showObstacles")
            .Property(label, Any(std::string_view("Show Dynamic Obstacles")))
            .Property(order, Any(2))
            .Member<&NavigationToolsControls::showOffMeshLinks>("showOffMeshLinks")
            .Property(label, Any(std::string_view("Show Off-Mesh Links")))
            .Property(order, Any(3))
            .Member<&NavigationToolsControls::showCrowdAgents>("showCrowdAgents")
            .Property(label, Any(std::string_view("Show Crowd Agents")))
            .Property(order, Any(4))
            .Member<&NavigationToolsControls::exportMode>("exportMode")
            .Property(label, Any(std::string_view("Save Export Mode")))
            .Property(tooltip, Any(std::string_view("Tiled enables streaming/obstacles; Full exports one blob")))
            .Property(order, Any(5))
            .Member<&NavigationToolsControls::saveSourcePath>("saveSourcePath")
            .Property(label, Any(std::string_view("Save Source Path (.navmesh)")))
            .Property(order, Any(6))
            .Member<&NavigationToolsControls::tileCount>("tileCount")
            .Property(label, Any(std::string_view("Tiles")))
            .Property(readOnly, Any(true))
            .Property(order, Any(7))
            .Member<&NavigationToolsControls::polyCount>("polyCount")
            .Property(label, Any(std::string_view("Polygons")))
            .Property(readOnly, Any(true))
            .Property(order, Any(8))
            .Member<&NavigationToolsControls::obstacleCount>("obstacleCount")
            .Property(label, Any(std::string_view("Active Obstacles")))
            .Property(readOnly, Any(true))
            .Property(order, Any(9))
            .Member<&NavigationToolsControls::offMeshLinkCount>("offMeshLinkCount")
            .Property(label, Any(std::string_view("Off-Mesh Links")))
            .Property(readOnly, Any(true))
            .Property(order, Any(10))
            .Member<&NavigationToolsControls::crowdAgentCount>("crowdAgentCount")
            .Property(label, Any(std::string_view("Crowd Agents")))
            .Property(readOnly, Any(true))
            .Property(order, Any(11))
            .Member<&NavigationToolsControls::navMeshRevision>("navMeshRevision")
            .Property(label, Any(std::string_view("NavMesh Revision")))
            .Property(readOnly, Any(true))
            .Property(order, Any(12))
            .Member<&NavigationToolsControls::savedAssetUuid>("savedAssetUuid")
            .Property(label, Any(std::string_view("Saved Asset UUID")))
            .Property(readOnly, Any(true))
            .Property(order, Any(13))
            .Member<&NavigationToolsControls::status>("status")
            .Property(label, Any(std::string_view("Status")))
            .Property(readOnly, Any(true))
            .Property(order, Any(14));
    }

    NavigationToolsPanelProvider::NavigationToolsPanelProvider(std::shared_ptr<NavigationEditorService> inService)
        : service(std::move(inService))
    {
    }

    std::string NavigationToolsPanelProvider::GetId() const
    {
        return PANEL_ID;
    }

    std::string NavigationToolsPanelProvider::GetTitle() const
    {
        return "Navigation Tools";
    }

    std::string NavigationToolsPanelProvider::GetMenuActionId() const
    {
        return MENU_ACTION_ID;
    }

    int NavigationToolsPanelProvider::GetMenuOrder() const
    {
        return 36;
    }

    editor::CommandService *NavigationToolsPanelProvider::GetCommands()
    {
        return &panelCommands;
    }

    std::unique_ptr<sky::ui::UIElement> NavigationToolsPanelProvider::CreateView(sky::ui::UITextSystem *text)
    {
        formSlot.Detach();
        hasRenderedControls = false;
        RefreshTelemetry();
        auto view            = formSlot.CreateView(text, "Navigation Tools", panelCommands,
                                                   {&controls, GetTypeNode(TypeInfo<NavigationToolsControls>::RegisteredId())},
                                                   [this] { ApplyEditsFromForm(); }, {300.f, 280.f});
        lastRenderedControls = controls;
        hasRenderedControls  = true;
        return view;
    }

    void NavigationToolsPanelProvider::Tick(float)
    {
        SKY_PROFILE_NAME("NavToolsPanel::Tick")
        if (!formSlot.HasActiveInteraction()) {
            RefreshTelemetry();
        }
    }

    bool NavigationToolsPanelProvider::ApplyControlEdits(const NavigationToolsControls &next)
    {
        if (!service) {
            return false;
        }
        controls = next;
        ApplyEditsFromForm();
        return true;
    }

    void NavigationToolsPanelProvider::ApplyEditsFromForm()
    {
        if (!service) {
            return;
        }
        service->SetDebugVisible(controls.debugVisible);
        NaviDebugDrawOptions opts;
        opts.showNavMesh      = controls.showNavMesh;
        opts.showObstacles    = controls.showObstacles;
        opts.showOffMeshLinks = controls.showOffMeshLinks;
        opts.showCrowdAgents  = controls.showCrowdAgents;
        service->SetDebugOptions(opts);
        if (static_cast<uint32_t>(controls.exportMode) < static_cast<uint32_t>(NaviMeshExportMode::END)) {
            service->SetSaveExportMode(controls.exportMode);
        }
        if (!controls.saveSourcePath.empty()) {
            service->SetSaveSourcePath(controls.saveSourcePath);
        }
        RefreshTelemetry();
    }

    void NavigationToolsPanelProvider::RefreshTelemetry()
    {
        SKY_PROFILE_NAME("NavToolsPanel::RefreshTelemetry")
        if (service) {
            controls.debugVisible     = service->IsDebugVisible();
            const auto &opts          = service->GetDebugOptions();
            controls.showNavMesh      = opts.showNavMesh;
            controls.showObstacles    = opts.showObstacles;
            controls.showOffMeshLinks = opts.showOffMeshLinks;
            controls.showCrowdAgents  = opts.showCrowdAgents;
            controls.exportMode       = service->GetSaveExportMode();
            controls.saveSourcePath   = service->GetSaveSourcePath();
            const Uuid savedId        = service->GetLastSavedAssetUuid();
            controls.savedAssetUuid   = savedId ? savedId.ToString() : std::string{};
        }

        World             *world = editor::EditorWorldContext::Get()->GetWorld();
        INavigationSystem *nav   = world ? static_cast<INavigationSystem *>(world->GetSubSystem(Name(INavigationSystem::NAME.data()))) : nullptr;
        if (nav) {
            const auto stats          = nav->GetStats();
            controls.tileCount        = stats.tileCount;
            controls.polyCount        = stats.polyCount;
            controls.obstacleCount    = stats.obstacleCount;
            controls.offMeshLinkCount = stats.offMeshLinkCount;
            controls.crowdAgentCount  = stats.crowdAgentCount;
            controls.navMeshRevision  = stats.revision;
            if (service && !service->GetError().empty()) {
                controls.status = "Error: " + service->GetError();
            } else if (service && !service->GetStatus().empty()) {
                controls.status = service->GetStatus();
            } else {
                controls.status = "Navigation ready";
            }
        } else {
            controls.tileCount        = 0;
            controls.polyCount        = 0;
            controls.obstacleCount    = 0;
            controls.offMeshLinkCount = 0;
            controls.crowdAgentCount  = 0;
            controls.navMeshRevision  = 0;
            controls.status           = world ? "World has no Navigation subsystem" : "No active World";
        }
        if (!hasRenderedControls || !SameToolsControls(controls, lastRenderedControls)) {
            lastRenderedControls = controls;
            hasRenderedControls  = true;
            formSlot.Refresh();
        }
    }

} // namespace sky::ai
