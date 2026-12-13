//
// Created on 2026/10/22.
//

#pragma once

#include <array>
#include <editor/core/command/CommandService.h>
#include <editor/core/document/SceneDocument.h>
#include <editor/core/property/PropertyChangeNotifier.h>
#include <editor/core/selection/SelectionService.h>
#include <editor/core/viewport/IViewportPicker.h>
#include <editor/core/viewport/TransformGizmo.h>
#include <editor/core/viewport/Viewport.h>
#include <memory>
#include <optional>

namespace sky {
    class TransformComponent;
}
namespace sky::editor {
    enum class ViewportNavigation { NONE, LOOK, PAN, ORBIT };
    class ViewportController {
    public:
        ViewportController(SelectionService &selection, CommandService &commands, PropertyChangeNotifier &changes);
        ~ViewportController();
        void      Bind(SceneDocument *document);
        void      SetEditing(bool value);
        bool      IsEditing() const;
        bool      CanTransform() const;
        bool      CanTransform(GizmoTool tool) const;
        void      SetTool(GizmoTool value);
        GizmoTool GetTool() const;
        void      ToggleSpace();
        bool      IsLocal() const;
        void      ToggleSnap();
        bool      IsSnapping() const;
        ViewportOverlayFlags GetOverlays() const noexcept
        {
            return overlays;
        }
        bool HasOverlay(ViewportOverlayFlagBit flag) const noexcept
        {
            return overlays.TestBit(flag);
        }
        void SetOverlay(ViewportOverlayFlagBit flag, bool enabled) noexcept
        {
            if (enabled)
                overlays |= flag;
            else
                overlays &= ~ViewportOverlayFlags(flag);
        }
        void ToggleOverlay(ViewportOverlayFlagBit flag) noexcept
        {
            SetOverlay(flag, !HasOverlay(flag));
        }
        void      SetVisualProvider(std::shared_ptr<const IGizmoVisualProvider> provider);
        bool      BuildGeometry(Vector2 extent, const GizmoStyle &style, GizmoGeometry &geometry);
        bool      BeginDrag(GizmoHandle handle, Vector2 pointer, Vector2 extent, const GizmoStyle &style);
        void      MovePointer(Vector2 point);
        void      Release();
        void      Cancel();
        bool      HasGesture() const;
        bool      HasPendingRelease() const
        {
            return dragging && releasePending;
        }
        bool                             IsNavigating() const;
        GizmoHandle                      ActiveHandle() const;
        void                             BeginNavigation(ViewportNavigation kind, Vector2 point, float height);
        bool                             NavigationKey(uint32_t key, bool down);
        void                             Tick(float seconds);
        bool                             FocusSelection();
        void                             SetPicker(std::shared_ptr<IViewportPicker> value);
        ViewportPickContext              PickContext();
        void                             SetPickSurface(uint64_t surface);
        void                             InvalidatePickLayout();
        void                             BeginClick();
        bool                             IsClickCandidate() const;
        bool                             HasPendingPick() const;
        void                             FinishClick(Vector2 point, Vector2 extent);
        void                             SetPickImageExtent(uint32_t width, uint32_t height);
        std::vector<ViewportProxyLayout> PickOverlay(Vector2 extent) const;
        std::vector<Uuid>                SelectedActors() const;
        void                             BuildSelectionGeometry(Vector2 extent, const ViewportSelectionStyle &, GizmoGeometry &) const;
        void                             ProcessPicking();
        const std::string               &Error() const;
        EditorCamera                     camera;
        ViewportControlSettings          settings;

    private:
        void                                        FinishDrag();
        void                                        SyncPickCamera();
        std::shared_ptr<IViewportPicker>            picker;
        std::optional<ViewportPickRequest>          pendingPick;
        ViewportPickContext                         pickContext;
        std::array<float, 8>                        pickCamera{};
        uint64_t                                    pickSerial     = 0;
        bool                                        clickCandidate = false;
        bool                                        pickSubmitted  = false;
        uint32_t                                    pickImageWidth = 0, pickImageHeight = 0;
        std::string                                 pickError;
        TransformComponent                         *Selected() const;
        bool                                        DragValid() const;
        GizmoDrawContext                            Context(Vector2 extent, const GizmoStyle &style) const;
        SelectionService                           &selection;
        CommandService                             &commands;
        PropertyChangeNotifier                     &changes;
        SelectionService::CallbackId                selectionCallback = 0;
        CommandService::CallbackId                  historyCallback   = 0;
        SceneDocument                              *document          = nullptr;
        WorldPtr                                    world;
        std::shared_ptr<void>                       callbackLifetime = std::make_shared<uint8_t>(0);
        std::weak_ptr<void>                         documentLifetime;
        std::weak_ptr<void>                         dragLifetime;
        SceneTransformState                         dragState;
        std::shared_ptr<const IGizmoVisualProvider> visualProvider;
        GizmoTool                                   tool     = GizmoTool::TRANSLATE;
        ViewportOverlayFlags                        overlays = ViewportOverlayFlagBit::GIZMO | ViewportOverlayFlagBit::GRID;
        bool                                        editing = true, local = false, snapping = false;
        bool                                        dragging       = false;
        bool                                        releasePending = false;
        bool                                        previewApplied = false;
        std::optional<Transform>                    pendingPreview;
        Transform                                   before, lastPreview;
        GizmoDrag                                   drag;
        GizmoHandle                                 active     = GizmoHandle::NONE;
        ViewportNavigation                          navigation = ViewportNavigation::NONE;
        Vector2                                     previousPointer;
        float                                       viewportHeight = 1;
        std::array<bool, 256>                       keys{};
        std::string                                 error;
    };
} // namespace sky::editor
