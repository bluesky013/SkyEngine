//
// Created on 2026/10/22.
//

#include <editor/shell/SceneViewport.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <editor/ui/UiDraw.h>
#include <editor/ui/UiTheme.h>
#include <ui/UIPaintContext.h>

namespace sky::editor {
    SceneViewport::SceneViewport(std::shared_ptr<ViewportController> controller) : controller(std::move(controller))
    {
        SetFocusable(true);
    }
    SceneViewport::~SceneViewport()
    {
        controller->Cancel();
    }
    const char *SceneViewport::GetTypeName() const
    {
        return "SceneViewport";
    }
    GizmoStyle SceneViewport::Style() const
    {
        const auto &theme = GetDefaultUiTheme();
        return {theme.metrics.gizmoLength,    theme.metrics.gizmoWidth,
                theme.metrics.gizmoHitRadius, {theme.colors.gizmoX, theme.colors.gizmoY, theme.colors.gizmoZ},
                theme.colors.white,           theme.colors.gizmoHighlight};
    }
    void SceneViewport::ArrangeChildren(const ui::UIRect &content)
    {
        Image::ArrangeChildren(content);
        if (content.left != contentRect.left || content.top != contentRect.top || content.right != contentRect.right ||
            content.bottom != contentRect.bottom)
            controller->InvalidatePickLayout();
        contentRect = content;
        if (extentChanged)
            extentChanged({content.Width(), content.Height()});
    }
    void SceneViewport::OnPaint(ui::UIPaintContext &paint)
    {
        SyncPickScale();
        Image::OnPaint(paint);
        const Vector2 proxyOrigin{contentRect.left, contentRect.top};
        const auto   &theme    = GetDefaultUiTheme();
        const auto    selected = controller->SelectedActors();
        paint.PushClip(contentRect);
        for (const auto &layout : controller->PickOverlay({contentRect.Width(), contentRect.Height()})) {
            const auto color = std::ranges::find(selected, layout.actor) != selected.end() ? theme.colors.selectionOutline : layout.color;
            for (uint32_t i = 1; i + 1 < layout.count; ++i) {
                const auto a = layout.points[0] + proxyOrigin, b = layout.points[i] + proxyOrigin, c = layout.points[i + 1] + proxyOrigin;
                paint.AddTriangle(a.x, a.y, b.x, b.y, c.x, c.y, color);
            }
        }
        paint.PopClip();
        GizmoGeometry geometry;
        const auto    style = Style();
        controller->BuildSelectionGeometry(
            {contentRect.Width(), contentRect.Height()},
            {theme.colors.selectionOutline, theme.colors.selectionOccluded, theme.metrics.selectionWidth, theme.metrics.selectionMarkerRadius},
            geometry);
        GizmoGeometry transform;
        if (controller->BuildGeometry({contentRect.Width(), contentRect.Height()}, style, transform))
            geometry.insert(geometry.end(), transform.begin(), transform.end());
        const Vector2 origin{contentRect.left, contentRect.top};
        paint.PushClip(contentRect);
        const auto triangle = [&](Vector2 a, Vector2 b, Vector2 c, uint32_t color) {
            a += origin;
            b += origin;
            c += origin;
            paint.AddTriangle(a.x, a.y, b.x, b.y, c.x, c.y, color);
        };
        for (const auto &shape : geometry) {
            const bool highlight = shape.handle == controller->ActiveHandle() || (!controller->HasGesture() && shape.handle == hover);
            const auto color     = highlight && shape.handle != GizmoHandle::NONE ? style.highlight : shape.color;
            if (shape.filled) {
                for (size_t i = 1; i + 1 < shape.points.size(); ++i)
                    triangle(shape.points[0], shape.points[i], shape.points[i + 1], color);
            } else {
                const size_t count = shape.points.size();
                for (size_t i = 0; i < (shape.closed ? count : count - 1); ++i) {
                    const auto  a = shape.points[i], b = shape.points[(i + 1) % count];
                    const auto  delta  = b - a;
                    const float length = delta.Length();
                    if (length < 1.e-5f)
                        continue;
                    const Vector2 normal = Vector2{-delta.y, delta.x} * (shape.width * .5f / length);
                    triangle(a + normal, b + normal, b - normal, color);
                    triangle(a + normal, b - normal, a - normal, color);
                }
            }
        }
        paint.PopClip();
        PaintProfilerHud(paint);
    }
    void SceneViewport::PaintProfilerHud(ui::UIPaintContext &paint) const
    {
        if (!controller || !controller->HasOverlay(ViewportOverlayFlagBit::PROFILER) || profilerModel == nullptr)
            return;
        const auto &theme = GetDefaultUiTheme();
        const float pad   = theme.metrics.padX;
        const float rowH  = theme.metrics.popupItemHeight;
        const float hudW  = std::min(std::max(0.0f, contentRect.Width() - pad * 2.0f),
                                     theme.metrics.fieldWidth + theme.metrics.buttonMinWidth);
        constexpr int kHudRows = 7;
        const float   hudH     = std::min(std::max(0.0f, contentRect.Height() - pad * 2.0f),
                                          theme.metrics.cellPadding * 2.0f + rowH * kHudRows);
        if (hudW <= pad * 2.0f || hudH <= rowH)
            return;

        const ui::UIRect hud{contentRect.left + pad, contentRect.top + pad, contentRect.left + pad + hudW, contentRect.top + pad + hudH};
        paint.PushClip(contentRect);
        uidraw::RoundedField(paint, hud, uidraw::WithAlpha(theme.colors.panel, 0.85f), theme.colors.border, theme.metrics.panelRadius);

        float       y    = hud.top + theme.metrics.cellPadding;
        const float left = hud.left + theme.metrics.cellPadding;
        const float right = hud.right - theme.metrics.cellPadding;
        const auto  line = [&](const std::string &text, uint32_t color) {
            if (y + rowH > hud.bottom)
                return;
            uidraw::Text(paint, text, theme.fonts.small, {left, y, right, y + rowH}, color, textSystem);
            y += rowH;
        };

        line("FrameGraph HUD", theme.colors.accentSoft);
        if (!profilerModel->HasSamples()) {
            line("Waiting for completed frames...", theme.colors.textMuted);
            paint.PopClip();
            return;
        }
        const FrameProfilerSample &s = profilerModel->Latest();
        char                       buf[160];
        if (s.gpuProfileAvailable) {
            std::snprintf(buf, sizeof(buf), "FPS: %.1f | CPU: %.2f ms | GPU: %.2f ms",
                          profilerModel->SmoothedFps(), profilerModel->SmoothedCpuMs(), profilerModel->SmoothedGpuMs());
        } else {
            std::snprintf(buf, sizeof(buf), "FPS: %.1f | CPU: %.2f ms | GPU: off",
                          profilerModel->SmoothedFps(), profilerModel->SmoothedCpuMs());
        }
        line(buf, theme.colors.text);

        std::snprintf(buf, sizeof(buf), "Passes: %u/%u (%u culled) | Draws: %u | Disp: %u",
                      s.livePasses, s.totalPasses, s.culledPasses, s.drawCalls, s.computeDispatches);
        line(buf, theme.colors.text);

        std::snprintf(buf, sizeof(buf), "Workers: %u/%u | Tasks: %u | Batches: %u",
                      s.prepareWorkers, s.encodeWorkers, s.encodeTasks, s.encodeBatches);
        line(buf, theme.colors.textMuted);

        const double savings = FrameProfilerModel::AliasingSavingsPercent(s.transientLogicalBytes, s.transientPhysicalBytes);
        std::snprintf(buf, sizeof(buf), "Alias [%s]: %.2f/%.2f MB (Save %.1f%%)",
                      s.aliasingMode == FrameAliasingMode::HEAP ? "Heap" : "Obj",
                      static_cast<double>(s.transientPhysicalBytes) / (1024.0 * 1024.0),
                      static_cast<double>(s.transientLogicalBytes) / (1024.0 * 1024.0),
                      savings);
        line(buf, theme.colors.text);

        std::snprintf(buf, sizeof(buf), "Cache PSO:%.0f%% RP:%.0f%% FB:%.0f%%",
                      FrameProfilerModel::CacheHitRatePercent(s.psoHits, s.psoMisses),
                      FrameProfilerModel::CacheHitRatePercent(s.renderPassHits, s.renderPassMisses),
                      FrameProfilerModel::CacheHitRatePercent(s.framebufferHits, s.framebufferMisses));
        line(buf, theme.colors.textMuted);

        std::snprintf(buf, sizeof(buf), "Barriers: %u | Uploads: %u pg / %u cp",
                      s.barriers, s.uploadPages, s.uploadCopyPasses);
        line(buf, theme.colors.textMuted);
        paint.PopClip();
    }
    ui::UIEventResult SceneViewport::OnPointerEvent(const ui::UIPointerEvent &event)
    {
        SyncPickScale();
        using ui::UIEventResult;
        using ui::UIPointerAction;
        if (!controller->IsEditing())
            return UIEventResult::UNHANDLED;
        const Vector2 point{event.x - contentRect.left, event.y - contentRect.top};
        const Vector2 extent{contentRect.Width(), contentRect.Height()};
        const float   threshold = GetDefaultUiTheme().metrics.viewportClickDistance;
        if (controller->IsClickCandidate()) {
            if (event.pointerId != pointerId)
                return UIEventResult::UNHANDLED;
            if (threshold != clickThreshold || event.action == UIPointerAction::WHEEL ||
                (event.action == UIPointerAction::DOWN && event.button != button)) {
                controller->Cancel();
                return UIEventResult::HANDLED;
            }
            clickExceeded |= (point - clickStart).Length() > clickThreshold;
            if (event.action == UIPointerAction::UP && event.button == button) {
                if (!clickExceeded && contentRect.Contains(event.x, event.y))
                    controller->FinishClick(point, extent);
                else
                    controller->Cancel();
            }
            return UIEventResult::HANDLED;
        }
        if (controller->IsNavigating() || controller->ActiveHandle() != GizmoHandle::NONE) {
            if (event.pointerId != pointerId)
                return UIEventResult::UNHANDLED;
            if (event.action == UIPointerAction::MOVE)
                controller->MovePointer(point);
            if (event.action == UIPointerAction::UP && event.button == button) {
                controller->MovePointer(point);
                controller->Release();
            }
            MarkPaintDirty();
            return UIEventResult::HANDLED;
        }
        if (!contentRect.Contains(event.x, event.y))
            return UIEventResult::UNHANDLED;
        if (event.action == UIPointerAction::WHEEL) {
            controller->Cancel();
            controller->settings.Normalize();
            controller->camera.Dolly(event.wheelDelta / 120.f * controller->settings.speed * .1f);
            return UIEventResult::HANDLED;
        }
        GizmoGeometry geometry;
        const auto    style = Style();
        controller->BuildGeometry(extent, style, geometry);
        hover = HitTestGizmo(geometry, point, style.hitRadius);
        if (event.action == UIPointerAction::DOWN) {
            pointerId = event.pointerId;
            button    = event.button;
            if (event.button == 1)
                controller->BeginNavigation(ViewportNavigation::LOOK, point, extent.y);
            else if (event.button == 2)
                controller->BeginNavigation(ViewportNavigation::PAN, point, extent.y);
            else if (event.button == 0 && orbitHeld && orbitHeld())
                controller->BeginNavigation(ViewportNavigation::ORBIT, point, extent.y);
            else if (event.button == 0 && hover != GizmoHandle::NONE)
                controller->BeginDrag(hover, point, extent, style);
            else if (event.button == 0) {
                clickStart     = point;
                clickThreshold = threshold;
                clickExceeded  = false;
                controller->BeginClick();
            }
            return UIEventResult::HANDLED;
        }
        MarkPaintDirty();
        return UIEventResult::UNHANDLED;
    }
    ui::UIEventResult SceneViewport::OnKeyEvent(const ui::UIKeyEvent &event)
    {
        return controller->NavigationKey(event.keyCode, event.action != ui::UIKeyAction::UP) ? ui::UIEventResult::HANDLED
                                                                                             : ui::UIEventResult::UNHANDLED;
    }
    void SceneViewport::OnPointerCancel(uint32_t id)
    {
        if (id == pointerId)
            controller->Cancel();
    }
    void SceneViewport::SyncPickScale()
    {
        const float scale = GetDefaultUiTheme().scale;
        if (pickScale != 0 && pickScale != scale)
            controller->InvalidatePickLayout();
        pickScale = scale;
    }
    void SceneViewport::OnPointerButtonConflict(uint32_t id)
    {
        if (id == pointerId && controller->IsClickCandidate())
            controller->Cancel();
    }
    bool SceneViewport::WantsPointerCapture() const
    {
        return controller->IsClickCandidate() || controller->IsNavigating() || controller->ActiveHandle() != GizmoHandle::NONE;
    }
} // namespace sky::editor
