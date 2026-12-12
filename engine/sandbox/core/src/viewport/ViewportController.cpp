//
// Created on 2026/10/22.
//

#include <editor/core/viewport/ViewportController.h>

#include <algorithm>
#include <cmath>
#include <core/logger/Logger.h>
#include <framework/world/TransformComponent.h>

namespace sky::editor {
    namespace {
        SceneTransformOperation TransformOperation(GizmoTool tool)
        {
            switch (tool) {
            case GizmoTool::TRANSLATE: return SceneTransformOperation::TRANSLATE;
            case GizmoTool::ROTATE: return SceneTransformOperation::ROTATE;
            case GizmoTool::SCALE: return SceneTransformOperation::SCALE;
            default: return SceneTransformOperation::END;
            }
        }
    } // namespace

    ViewportController::ViewportController(SelectionService &selection, CommandService &commands, PropertyChangeNotifier &changes)
        : selection(selection), commands(commands), changes(changes), visualProvider(std::make_shared<DefaultGizmoVisualProvider>())
    {
        selectionCallback = selection.AddChangedCallback([this]() { Cancel(); });
        historyCallback   = commands.AddBeforeHistoryCallback([this]() { Cancel(); });
    }
    ViewportController::~ViewportController()
    {
        callbackLifetime.reset();
        Cancel();
        selection.RemoveChangedCallback(selectionCallback);
        commands.RemoveBeforeHistoryCallback(historyCallback);
    }
    void ViewportController::Bind(SceneDocument *value)
    {
        if (value == document && (!value || (!documentLifetime.expired() && world.Get() == value->GetWorld())))
            return;
        const std::weak_ptr<void> previousLifetime = callbackLifetime;
        Cancel();
        if (previousLifetime.expired())
            return;
        callbackLifetime                          = std::make_shared<uint8_t>(0);
        const std::weak_ptr<void> currentLifetime = callbackLifetime;
        const bool                changed         = value != document || (value && documentLifetime.expired());
        if (changed) {
            commands.Clear();
            if (currentLifetime.expired())
                return;
            camera = {};
        }
        ++pickContext.document;
        document         = value;
        documentLifetime = value ? value->GetLifetime() : std::weak_ptr<void>{};
        world            = value ? value->GetWorld() : nullptr;
    }
    void ViewportController::SetEditing(bool value)
    {
        if (editing != value)
            Cancel();
        editing = value;
    }
    bool ViewportController::IsEditing() const
    {
        return editing && document && !documentLifetime.expired() && world && document->GetWorld() == world.Get();
    }
    TransformComponent *ViewportController::Selected() const
    {
        const auto &items = selection.GetSelection();
        if (!IsEditing() || items.size() != 1 || items.front().type != SelectionType::ENTITY)
            return nullptr;
        auto *actor = world->GetActorByUuid(items.front().id);
        return actor ? actor->GetComponent<TransformComponent>() : nullptr;
    }
    bool ViewportController::CanTransform() const
    {
        return CanTransform(GizmoTool::TRANSLATE) || CanTransform(GizmoTool::ROTATE) || CanTransform(GizmoTool::SCALE);
    }
    bool ViewportController::CanTransform(GizmoTool requestedTool) const
    {
        const auto *selected = Selected();
        return selected && document->CanEditTransform(selected->GetActor()->GetUuid(), TransformOperation(requestedTool));
    }
    void ViewportController::SetTool(GizmoTool value)
    {
        Cancel();
        tool = value;
    }
    GizmoTool ViewportController::GetTool() const
    {
        return tool;
    }
    void ViewportController::ToggleSpace()
    {
        if (tool != GizmoTool::SCALE) {
            Cancel();
            local = !local;
        }
    }
    bool ViewportController::IsLocal() const
    {
        return local || tool == GizmoTool::SCALE;
    }
    void ViewportController::ToggleSnap()
    {
        Cancel();
        snapping = !snapping;
    }
    bool ViewportController::IsSnapping() const
    {
        return snapping;
    }
    void ViewportController::SetVisualProvider(std::shared_ptr<const IGizmoVisualProvider> value)
    {
        Cancel();
        visualProvider = value ? std::move(value) : std::make_shared<DefaultGizmoVisualProvider>();
    }
    GizmoDrawContext ViewportController::Context(Vector2 extent, const GizmoStyle &style) const
    {
        GizmoDrawContext context;
        context.camera = camera;
        context.extent = extent;
        context.tool   = tool;
        context.local  = IsLocal();
        context.style  = style;
        if (auto *target = Selected())
            context.world = target->GetWorldTransform();
        return context;
    }
    bool ViewportController::BuildGeometry(Vector2 extent, const GizmoStyle &style, GizmoGeometry &geometry)
    {
        geometry.clear();
        if (!CanTransform(tool) || tool == GizmoTool::SELECT)
            return true;
        Vector2 pivot;
        if (!camera.Project(Selected()->GetWorldTransform().translation, extent, pivot))
            return true;
        const auto provider = visualProvider;
        if (!provider->Build(Context(extent, style), geometry, error) || !ValidateGizmoGeometry(geometry, error)) {
            geometry.clear();
            return false;
        }
        return true;
    }
    bool ViewportController::BeginDrag(GizmoHandle handle, Vector2 pointer, Vector2 extent, const GizmoStyle &style)
    {
        Cancel();
        const auto *target = Selected();
        if (!target || !CanTransform(tool) || !document->ReadTransform(target->GetActor()->GetUuid(), dragState))
            return false;
        before = lastPreview = dragState.local;
        if (!drag.Begin(Context(extent, style), handle, pointer, before, dragState.parentWorld, error))
            return false;
        dragLifetime = document->GetEditLifetime();
        dragging     = true;
        active       = handle;
        return true;
    }
    bool ViewportController::DragValid() const
    {
        return IsEditing() && !dragLifetime.expired() && document->IsTransformPreviewCurrent(dragState, lastPreview);
    }
    void ViewportController::MovePointer(Vector2 point)
    {
        settings.Normalize();
        if (dragging) {
            if (releasePending)
                return;
            Transform value;
            if (drag.Update(point, snapping, settings, value))
                pendingPreview = value;
        } else if (navigation != ViewportNavigation::NONE) {
            const auto delta = point - previousPointer;
            if (navigation == ViewportNavigation::PAN)
                camera.Pan(delta.x, delta.y, viewportHeight);
            else
                camera.Look(delta.x, delta.y, settings.sensitivity * .01745329252f, navigation == ViewportNavigation::ORBIT);
            previousPointer = point;
        }
    }
    void ViewportController::Release()
    {
        if (dragging) {
            releasePending = true;
            return;
        }
        navigation = ViewportNavigation::NONE;
        keys.fill(false);
    }
    void ViewportController::FinishDrag()
    {
        releasePending = false;
        if (!dragging || !DragValid()) {
            Cancel();
            return;
        }
        const auto                after     = lastPreview;
        const std::weak_ptr<void> weak      = callbackLifetime;
        const bool                cancelled = !previewApplied || document->CancelTransformPreview(dragState, lastPreview);
        if (weak.expired())
            return;
        if (!dragging || documentLifetime.expired()) {
            Cancel();
            return;
        }
        if (!cancelled) {
            error = document->GetLastError();
            Cancel();
            return;
        }
        dragging       = false;
        previewApplied = false;
        active         = GizmoHandle::NONE;
        if (!SameSceneTransform(before, after)) {
            auto command = document->MakeTransformCommand(dragState, after);
            if (!command) {
                error = document->GetLastError();
                if (error.empty()) {
                    error = "The scene rejected the transform operation";
                }
                changes.Notify();
                return;
            }
            auto complete = [this, weak, editLifetime = document->GetEditLifetime()](CommandCompletion result) {
                if (weak.expired() || editLifetime.expired())
                    return;
                if (result == CommandCompletion::SUCCEEDED) {
                    error.clear();
                    return;
                }
                error = document->GetLastError();
                if (error.empty())
                    error = result == CommandCompletion::CANCELLED ? "The scene transform operation was cancelled"
                                                                   : "The scene rejected the transform operation";
                changes.Notify();
            };
            commands.RequestExecute(std::move(command), std::move(complete));
        } else {
            changes.Notify();
        }
    }
    void ViewportController::Cancel()
    {
        clickCandidate = false;
        if (pendingPick && picker)
            picker->Cancel(pendingPick->context);
        pendingPick.reset();
        pickSubmitted = false;
        pickError.clear();
        const bool wasPreviewed = dragging && previewApplied;
        dragging                = false;
        releasePending          = false;
        previewApplied          = false;
        pendingPreview.reset();
        active     = GizmoHandle::NONE;
        navigation = ViewportNavigation::NONE;
        keys.fill(false);
        if (wasPreviewed) {
            const std::weak_ptr<void> weak = callbackLifetime;
            if (document && !documentLifetime.expired() && !dragLifetime.expired() && document->CancelTransformPreview(dragState, lastPreview)) {
                if (!weak.expired())
                    changes.Notify();
            }
        }
    }
    bool ViewportController::HasGesture() const
    {
        return dragging || IsNavigating() || clickCandidate || pendingPick.has_value();
    }
    bool ViewportController::IsNavigating() const
    {
        return navigation != ViewportNavigation::NONE;
    }
    GizmoHandle ViewportController::ActiveHandle() const
    {
        return active;
    }
    void ViewportController::BeginNavigation(ViewportNavigation kind, Vector2 point, float height)
    {
        Cancel();
        if (!IsEditing())
            return;
        navigation      = kind;
        previousPointer = point;
        viewportHeight  = height;
        if (kind == ViewportNavigation::ORBIT) {
            if (auto *target = Selected()) {
                camera.pivot         = target->GetWorldTransform().translation;
                camera.orbitDistance = std::max(camera.nearPlane * 2.f, (camera.position - camera.pivot).Length());
                const auto forward   = camera.pivot - camera.position;
                camera.yaw           = std::atan2(forward.x, -forward.z);
                camera.pitch         = std::asin(std::clamp(forward.y / camera.orbitDistance, -.999f, .999f));
            }
        }
    }
    bool ViewportController::NavigationKey(uint32_t key, bool down)
    {
        if (navigation != ViewportNavigation::LOOK || key >= keys.size())
            return false;
        if (key != 'W' && key != 'A' && key != 'S' && key != 'D' && key != 'Q' && key != 'E' && key != 0x10)
            return false;
        keys[key] = down;
        return true;
    }
    void ViewportController::Tick(float seconds)
    {
        settings.Normalize();
        const std::weak_ptr<void> weak = callbackLifetime;
        if (dragging && !DragValid())
            Cancel();
        if (weak.expired())
            return;
        if (dragging && pendingPreview) {
            const auto value = *pendingPreview;
            pendingPreview.reset();
            const auto previous     = lastPreview;
            const bool wasPreviewed = previewApplied;
            lastPreview             = value;
            previewApplied          = true;
            const bool accepted     = document->PreviewTransform(dragState, value);
            if (weak.expired())
                return;
            if (documentLifetime.expired()) {
                Cancel();
                return;
            }
            if (!accepted) {
                lastPreview    = previous;
                previewApplied = wasPreviewed;
                error          = document->GetLastError();
                Cancel();
                return;
            }
            if (!dragging)
                return;
            changes.Notify();
            if (weak.expired())
                return;
        }
        if (dragging && releasePending)
            FinishDrag();
        if (weak.expired())
            return;
        if (navigation == ViewportNavigation::LOOK) {
            camera.Fly({float(keys['D']) - float(keys['A']), float(keys['E']) - float(keys['Q']), float(keys['W']) - float(keys['S'])}, seconds,
                       settings.speed * (keys[0x10] ? settings.boost : 1.f));
        }
    }
    bool ViewportController::FocusSelection()
    {
        Cancel();
        if (auto *target = Selected()) {
            camera.Focus(target->GetWorldTransform().translation);
            return true;
        }
        return false;
    }
    std::vector<Uuid> ViewportController::SelectedActors() const
    {
        std::vector<Uuid> result;
        if (!IsEditing())
            return result;
        for (const auto &item : selection.GetSelection())
            if (item.type == SelectionType::ENTITY && world->GetActorByUuid(item.id) && std::ranges::find(result, item.id) == result.end())
                result.push_back(item.id);
        return result;
    }
    void ViewportController::BuildSelectionGeometry(Vector2 extent, const ViewportSelectionStyle &style, GizmoGeometry &output) const
    {
        for (const auto &id : SelectedActors()) {
            const auto feedback = picker ? picker->SelectionBounds(id) : ViewportSelectionBounds{};
            if (feedback.surface)
                continue;
            if (feedback.bounds) {
                std::array<Vector3, 8> corners;
                const auto            &bounds = *feedback.bounds;
                for (uint32_t i = 0; i < 8; ++i)
                    corners[i] = {i & 1 ? bounds.max.x : bounds.min.x, i & 2 ? bounds.max.y : bounds.min.y, i & 4 ? bounds.max.z : bounds.min.z};
                for (uint32_t i = 0; i < 8; ++i)
                    for (uint32_t bit = 1; bit <= 4; bit *= 2) {
                        if (i & bit)
                            continue;
                        ViewportPickProxy proxy;
                        proxy.shape = ViewportSegmentProxy{corners[i], corners[i | bit], style.width};
                        proxy.color = style.visible;
                        ViewportProxyLayout layout;
                        if (ProjectViewportPickProxy(proxy, camera, extent, layout))
                            output.push_back(
                                {.points = {layout.points.begin(), layout.points.begin() + layout.count}, .color = style.visible, .filled = true});
                    }
            } else {
                auto *const actor     = world->GetActorByUuid(id);
                const auto *transform = actor ? actor->GetComponent<TransformComponent>() : nullptr;
                Vector2     center;
                if (transform && camera.Project(transform->GetWorldTransform().translation, extent, center)) {
                    const float r = style.markerRadius;
                    output.push_back(
                        {.points = {{center.x, center.y - r}, {center.x + r, center.y}, {center.x, center.y + r}, {center.x - r, center.y}},
                         .color  = style.visible,
                         .width  = style.width,
                         .closed = true});
                }
            }
        }
    }
    void ViewportController::SetPicker(std::shared_ptr<IViewportPicker> value)
    {
        Cancel();
        picker = std::move(value);
    }
    void ViewportController::SyncPickCamera()
    {
        const std::array<float, 8> current{camera.position.x, camera.position.y,  camera.position.z, camera.yaw,
                                           camera.pitch,      camera.verticalFov, camera.nearPlane,  camera.farPlane};
        if (current != pickCamera) {
            clickCandidate = false;
            if (pendingPick && picker)
                picker->Cancel(pendingPick->context);
            pendingPick.reset();
            pickSubmitted = false;
            pickCamera    = current;
            ++pickContext.camera;
        }
    }
    ViewportPickContext ViewportController::PickContext()
    {
        SyncPickCamera();
        return pickContext;
    }
    void ViewportController::SetPickSurface(uint64_t surface)
    {
        if (surface != pickContext.surface) {
            Cancel();
            pickContext.surface = surface;
        }
    }
    void ViewportController::InvalidatePickLayout()
    {
        Cancel();
        ++pickContext.layout;
    }
    void ViewportController::BeginClick()
    {
        Cancel();
        SyncPickCamera();
        if (IsEditing()) {
            clickCandidate = true;
            ++pickContext.request;
        }
    }
    bool ViewportController::IsClickCandidate() const
    {
        return clickCandidate;
    }
    bool ViewportController::HasPendingPick() const
    {
        return pendingPick.has_value();
    }
    void ViewportController::FinishClick(Vector2 point, Vector2 extent)
    {
        SyncPickCamera();
        if (!clickCandidate || !IsEditing())
            return;
        clickCandidate = false;
        if (!picker) {
            pickError = "Viewport picking is unavailable on this renderer";
            return;
        }
        if (extent.x <= 0 || extent.y <= 0)
            return;
        ViewportPickRequest request;
        if (!MakeViewportPickRequest(camera, point, extent, pickImageWidth ? pickImageWidth : uint32_t(extent.x),
                                     pickImageHeight ? pickImageHeight : uint32_t(extent.y), pickContext, request))
            return;
        const auto prepared = picker->Context();
        if (prepared.document == pickContext.document && prepared.camera == pickContext.camera)
            request.context.scene = prepared.scene;
        request.context.providers = prepared.providers;
        pendingPick               = request;
        pickSerial                = picker->PreparationSerial();
        pickError                 = "Picking: preparing scene geometry";
    }
    void ViewportController::SetPickImageExtent(uint32_t width, uint32_t height)
    {
        if (pickImageWidth != width || pickImageHeight != height) {
            InvalidatePickLayout();
            pickImageWidth  = width;
            pickImageHeight = height;
        }
    }
    std::vector<ViewportProxyLayout> ViewportController::PickOverlay(Vector2 extent) const
    {
        return picker && IsEditing() ? picker->Overlay(camera, extent) : std::vector<ViewportProxyLayout>{};
    }
    void ViewportController::ProcessPicking()
    {
        SyncPickCamera();
        if (!pendingPick || !picker || !IsEditing() || pickSerial == picker->PreparationSerial())
            return;
        pickSerial         = picker->PreparationSerial();
        const auto context = picker->Context();
        if (context.document != pickContext.document || context.camera != pickContext.camera)
            return;
        if (!pendingPick->context.scene)
            pendingPick->context.scene = context.scene;
        if (pendingPick->context.scene != context.scene || (pickSubmitted && pendingPick->context.providers != context.providers)) {
            Cancel();
            return;
        }
        ViewportPickResult result;
        if (!pickSubmitted) {
            pendingPick->context.providers = context.providers;
            result                         = picker->Submit(*pendingPick);
            pickSubmitted                  = result.status == ViewportPickStatus::PENDING;
        }
        if (pickSubmitted)
            result = picker->Poll(pendingPick->context);
        if (result.context != pendingPick->context) {
            Cancel();
            return;
        }
        pickError = result.message;
        if (result.status == ViewportPickStatus::PENDING)
            return;
        picker->Cancel(pendingPick->context);
        pendingPick.reset();
        pickSubmitted = false;
        if (result.status == ViewportPickStatus::HIT) {
            if (world->GetActorByUuid(result.actor))
                selection.SetSelection({{SelectionType::ENTITY, result.actor}});
        } else if (result.status == ViewportPickStatus::MISS)
            selection.Clear();
        pickError = result.message;
    }
    const std::string &ViewportController::Error() const
    {
        return pickError.empty() ? error : pickError;
    }
} // namespace sky::editor
