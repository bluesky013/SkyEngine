//
// Created on 2026/12/13.
//

#include <editor/shell/panels/FrameGraphProfilerPanel.h>

#include <algorithm>
#include <cstdio>
#include <editor/ui/UiDraw.h>
#include <editor/ui/UiTheme.h>
#include <editor/widgets/UiSkin.h>
#include <ui/UIPaintContext.h>

namespace sky::editor {

    namespace {
        std::string FormatMs(double ms)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.2f ms", ms);
            return buf;
        }

        std::string FormatMb(uint64_t bytes)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
            return buf;
        }

        std::string FormatKb(uint64_t bytes)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
            return buf;
        }

        std::string FormatPct(double pct)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.1f%%", pct);
            return buf;
        }

        std::string FormatCacheLine(uint64_t hits, uint64_t misses)
        {
            const uint64_t total = hits + misses;
            if (total == 0)
                return "0.0% (0/0)";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.1f%% (%llu/%llu)",
                          FrameProfilerModel::CacheHitRatePercent(hits, misses),
                          static_cast<unsigned long long>(hits),
                          static_cast<unsigned long long>(total));
            return buf;
        }

        const char *AliasingModeName(FrameAliasingMode mode) noexcept
        {
            return mode == FrameAliasingMode::HEAP ? "Heap" : "Object";
        }
    } // namespace

    FrameGraphProfilerPanel::FrameGraphProfilerPanel(FrameProfilerModel *inModel, sky::ui::UITextSystem *text, std::string inTitle)
        : model(inModel), textSystem(text), title(std::move(inTitle))
    {
    }

    void FrameGraphProfilerPanel::SetTitleBarVisible(bool visible)
    {
        titleVisible = visible;
        MarkPaintDirty();
    }

    void FrameGraphProfilerPanel::SetModel(FrameProfilerModel *inModel)
    {
        model = inModel;
        MarkPaintDirty();
    }

    void FrameGraphProfilerPanel::ComputeControlRects(const sky::ui::UIRect &content, const UiTheme &theme,
                                                      sky::ui::UIRect &gpuRect, sky::ui::UIRect &aliasRect) const
    {
        const float pad  = theme.metrics.padX;
        const float gap  = theme.metrics.itemSpacing;
        const float btnH = theme.metrics.frameHeight;
        const float top  = content.top + theme.metrics.cellPadding;
        const float availW = std::max(0.0f, content.Width() - pad * 2.0f - gap);
        const float halfW  = availW * 0.5f;
        gpuRect            = {content.left + pad, top, content.left + pad + halfW, top + btnH};
        aliasRect          = {gpuRect.right + gap, top, content.right - pad, top + btnH};
    }

    sky::ui::UIRect FrameGraphProfilerPanel::GetGpuToggleRect() const
    {
        const UiTheme &theme = GetDefaultUiTheme();
        const UiSkin   skin(theme, textSystem);
        const auto     content = skin.PanelContentRect(GetBounds(), titleVisible);
        sky::ui::UIRect gpuRect, aliasRect;
        ComputeControlRects(content, theme, gpuRect, aliasRect);
        return gpuRect;
    }

    sky::ui::UIRect FrameGraphProfilerPanel::GetAliasingToggleRect() const
    {
        const UiTheme &theme = GetDefaultUiTheme();
        const UiSkin   skin(theme, textSystem);
        const auto     content = skin.PanelContentRect(GetBounds(), titleVisible);
        sky::ui::UIRect gpuRect, aliasRect;
        ComputeControlRects(content, theme, gpuRect, aliasRect);
        return aliasRect;
    }

    sky::ui::UIEventResult FrameGraphProfilerPanel::OnPointerEvent(const sky::ui::UIPointerEvent &event)
    {
        const UiTheme &theme = GetDefaultUiTheme();
        const UiSkin   skin(theme, textSystem);
        const auto     content = skin.PanelContentRect(GetBounds(), titleVisible);
        if (!content.Contains(event.x, event.y)) {
            if (hoverGpu || hoverAlias) {
                hoverGpu   = false;
                hoverAlias = false;
                MarkPaintDirty();
            }
            return sky::ui::UIEventResult::UNHANDLED;
        }

        sky::ui::UIRect gpuRect, aliasRect;
        ComputeControlRects(content, theme, gpuRect, aliasRect);

        if (event.action == sky::ui::UIPointerAction::MOVE) {
            const bool nextGpu   = gpuRect.Contains(event.x, event.y);
            const bool nextAlias = aliasRect.Contains(event.x, event.y);
            if (nextGpu != hoverGpu || nextAlias != hoverAlias) {
                hoverGpu   = nextGpu;
                hoverAlias = nextAlias;
                MarkPaintDirty();
            }
            return sky::ui::UIEventResult::HANDLED;
        }

        if (event.action == sky::ui::UIPointerAction::DOWN && event.button == 0) {
            if (model != nullptr) {
                if (gpuRect.Contains(event.x, event.y)) {
                    model->ToggleGpuProfiling();
                    MarkPaintDirty();
                    return sky::ui::UIEventResult::HANDLED;
                }
                if (aliasRect.Contains(event.x, event.y)) {
                    model->ToggleAliasingMode();
                    MarkPaintDirty();
                    return sky::ui::UIEventResult::HANDLED;
                }
            }
            return sky::ui::UIEventResult::UNHANDLED;
        }

        if (event.action == sky::ui::UIPointerAction::WHEEL) {
            const float bodyTop   = gpuRect.bottom + theme.metrics.cellPadding;
            const float bodyH     = std::max(0.0f, content.bottom - bodyTop);
            const float maxScroll = std::max(0.0f, lastContentHeight - bodyH);
            scrollOffset          = std::clamp(scrollOffset - event.wheelDelta * theme.metrics.rowHeight, 0.0f, maxScroll);
            MarkPaintDirty();
            return sky::ui::UIEventResult::HANDLED;
        }

        return sky::ui::UIEventResult::UNHANDLED;
    }

    void FrameGraphProfilerPanel::OnPaint(sky::ui::UIPaintContext &context)
    {
        const UiTheme &theme = GetDefaultUiTheme();
        const UiSkin   skin(theme, textSystem);
        const auto     content = skin.PanelContentRect(GetBounds(), titleVisible);
        skin.DrawPanel(context, GetBounds(), title, titleVisible);

        sky::ui::UIRect gpuRect, aliasRect;
        ComputeControlRects(content, theme, gpuRect, aliasRect);

        const bool              gpuEnabled = model != nullptr && model->IsGpuProfilingEnabled();
        const FrameAliasingMode mode       = model != nullptr ? model->GetAliasingMode() : FrameAliasingMode::OBJECT;
        const std::string       gpuLabel   = gpuEnabled ? "GPU Timestamps: On" : "GPU Timestamps: Off";
        const std::string       aliasLabel = std::string("Aliasing: ") + AliasingModeName(mode);

        skin.DrawToolItem(context, gpuRect, gpuLabel, hoverGpu, model != nullptr, gpuEnabled);
        skin.DrawToolItem(context, aliasRect, aliasLabel, hoverAlias, model != nullptr, mode == FrameAliasingMode::HEAP);

        const float pad      = theme.metrics.padX;
        const float rowH     = theme.metrics.rowHeight;
        const float sectionH = theme.metrics.sectionHeight;
        const float barH     = theme.metrics.sliderTrackHeight;
        const float sbW      = theme.metrics.scrollBarWidth;
        const float bodyTop  = gpuRect.bottom + theme.metrics.cellPadding;

        const sky::ui::UIRect body{content.left, bodyTop, content.right - sbW, content.bottom};
        const sky::ui::UIRect scrollTrack{content.right - sbW, bodyTop, content.right, content.bottom};

        if (body.Height() <= 0.0f || body.Width() <= 0.0f) {
            return;
        }

        const float maxScroll = std::max(0.0f, lastContentHeight - body.Height());
        scrollOffset          = std::clamp(scrollOffset, 0.0f, maxScroll);

        context.PushClip(body);
        float    y        = body.top - scrollOffset;
        uint32_t rowIndex = 0;

        const auto drawSection = [&](const std::string &heading) {
            const sky::ui::UIRect rect{body.left + theme.metrics.hairline, y, body.right - theme.metrics.hairline, y + sectionH};
            if (rect.bottom > body.top && rect.top < body.bottom) {
                skin.DrawSectionHeader(context, rect, heading);
            }
            y += sectionH + theme.metrics.hairline;
            rowIndex = 0;
        };

        const auto drawKV = [&](const std::string &label, const std::string &value, uint32_t valueColor = 0) {
            const sky::ui::UIRect rect{body.left, y, body.right, y + rowH};
            if (rect.bottom > body.top && rect.top < body.bottom) {
                skin.DrawRow(context, rect, (rowIndex % 2 == 0) ? RowState::Normal : RowState::Alt);
                const float mid = rect.left + rect.Width() * 0.48f;
                uidraw::Text(context, label, theme.fonts.label, {rect.left + pad, rect.top, mid, rect.bottom},
                             theme.colors.textMuted, textSystem, uidraw::HAlign::Left);
                uidraw::Text(context, value, theme.fonts.value, {mid, rect.top, rect.right - pad, rect.bottom},
                             valueColor != 0 ? valueColor : theme.colors.text, textSystem, uidraw::HAlign::Right);
            }
            y += rowH;
            ++rowIndex;
        };

        const auto drawBarRow = [&](const std::string &label, double ms, double maxMs, uint32_t fillColor) {
            const sky::ui::UIRect rect{body.left, y, body.right, y + rowH};
            if (rect.bottom > body.top && rect.top < body.bottom) {
                skin.DrawRow(context, rect, (rowIndex % 2 == 0) ? RowState::Normal : RowState::Alt);
                const float labelEnd  = rect.left + pad + rect.Width() * 0.34f;
                const float valueW    = theme.metrics.sliderValueWidth + theme.metrics.cellPadding;
                const float barLeft   = labelEnd + theme.metrics.cellPadding;
                const float barRight  = std::max(barLeft, rect.right - pad - valueW - theme.metrics.cellPadding);
                const float barTop    = rect.top + (rowH - barH) * 0.5f;
                const float ratio     = maxMs > 0.0 ? static_cast<float>(std::clamp(ms / maxMs, 0.0, 1.0)) : 0.0f;
                uidraw::Text(context, label, theme.fonts.label, {rect.left + pad, rect.top, labelEnd, rect.bottom},
                             theme.colors.text, textSystem, uidraw::HAlign::Left);
                if (barRight > barLeft) {
                    const sky::ui::UIRect track{barLeft, barTop, barRight, barTop + barH};
                    uidraw::RoundedRect(context, track, theme.colors.sliderTrack, theme.metrics.fieldRadius * 0.5f);
                    if (ratio > 0.0f) {
                        const sky::ui::UIRect fill{barLeft, barTop, barLeft + (barRight - barLeft) * ratio, barTop + barH};
                        uidraw::RoundedRect(context, fill, fillColor, theme.metrics.fieldRadius * 0.5f);
                    }
                }
                uidraw::Text(context, FormatMs(ms), theme.fonts.small, {rect.right - pad - valueW, rect.top, rect.right - pad, rect.bottom},
                             theme.colors.text, textSystem, uidraw::HAlign::Right);
            }
            y += rowH;
            ++rowIndex;
        };

        if (model == nullptr || !model->HasSamples()) {
            drawSection("Overview");
            const sky::ui::UIRect msg{body.left + pad, y, body.right - pad, y + rowH};
            uidraw::Text(context, "Waiting for completed frames...", theme.fonts.label, msg, theme.colors.textMuted, textSystem);
            y += rowH;
        } else {
            const FrameProfilerSample &s = model->Latest();

            drawSection("Overview");
            {
                char fpsBuf[64];
                std::snprintf(fpsBuf, sizeof(fpsBuf), "%.1f fps (%.2f ms)", model->SmoothedFps(), model->SmoothedFrameMs());
                drawKV("Frame Rate", fpsBuf);
            }
            drawKV("CPU Total (EMA)", FormatMs(model->SmoothedCpuMs()));
            drawKV("GPU Total (EMA)", s.gpuProfileAvailable ? FormatMs(model->SmoothedGpuMs()) : "Off",
                   s.gpuProfileAvailable ? theme.colors.accentSoft : theme.colors.textMuted);
            {
                char passBuf[64];
                std::snprintf(passBuf, sizeof(passBuf), "%u / %u (%u culled)", s.livePasses, s.totalPasses, s.culledPasses);
                drawKV("Passes (Live/Total)", passBuf);
            }
            {
                char kindBuf[96];
                std::snprintf(kindBuf, sizeof(kindBuf), "R:%u  C:%u  Copy:%u  Custom:%u",
                              s.rasterPasses, s.computePasses, s.copyPasses, s.customPasses);
                drawKV("Pass Breakdown", kindBuf);
            }
            {
                char workBuf[96];
                std::snprintf(workBuf, sizeof(workBuf), "%u draws | %u dispatches | %u barriers",
                              s.drawCalls, s.computeDispatches, s.barriers);
                drawKV("Workload", workBuf);
            }

            drawSection("CPU Stages (EMA)");
            const double cpuScale = std::max(model->SmoothedCpuMs(), 0.1);
            drawBarRow("Apply", model->SmoothedApplyMs(), cpuScale, theme.colors.accentSoft);
            drawBarRow("Prepare", model->SmoothedPrepareMs(), cpuScale, theme.colors.accentSoft);
            drawBarRow("Build Graph", model->SmoothedBuildGraphMs(), cpuScale, theme.colors.accent);
            drawBarRow("Compile", model->SmoothedCompileMs(), cpuScale, theme.colors.accent);
            drawBarRow("Encode Wait", model->SmoothedEncodeWaitMs(), cpuScale, theme.colors.accentHover);
            drawBarRow("Submit", model->SmoothedSubmitMs(), cpuScale, theme.colors.accentSoft);

            drawSection("GPU Pass Intervals");
            if (s.gpuProfileAvailable && !s.gpuPasses.empty()) {
                double maxPassMs = std::max(s.gpuTotalMs, 0.05);
                for (const auto &pass : s.gpuPasses) {
                    maxPassMs = std::max(maxPassMs, pass.gpuMs);
                }
                for (const auto &pass : s.gpuPasses) {
                    const std::string label = pass.label.empty() ? "<unnamed pass>" : pass.label;
                    drawBarRow(label, pass.gpuMs, maxPassMs, theme.colors.accentSoft);
                }
            } else {
                const sky::ui::UIRect hint{body.left + pad, y, body.right - pad, y + rowH};
                const char           *msg = gpuEnabled ? "Collecting GPU timestamps..." : "Enable GPU Timestamps to inspect per-pass timings";
                if (hint.bottom > body.top && hint.top < body.bottom) {
                    uidraw::Text(context, msg, theme.fonts.small, hint, theme.colors.textMuted, textSystem);
                }
                y += rowH;
            }

            drawSection("Workers & Parallelism");
            {
                char prepBuf[96];
                std::snprintf(prepBuf, sizeof(prepBuf), "%u workers | %u chunks%s",
                              s.prepareWorkers, s.prepareChunks, s.prepareSerialFallback ? " (serial)" : "");
                drawKV("Prepare", prepBuf);
            }
            {
                char encBuf[96];
                std::snprintf(encBuf, sizeof(encBuf), "%u workers | %u tasks | %u batches%s",
                              s.encodeWorkers, s.encodeTasks, s.encodeBatches, s.encodeSerialFallback ? " (serial)" : "");
                drawKV("Encode", encBuf);
            }

            drawSection("Transient Aliasing");
            drawKV("Active Mode", AliasingModeName(s.aliasingMode));
            {
                const double savings = FrameProfilerModel::AliasingSavingsPercent(s.transientLogicalBytes, s.transientPhysicalBytes);
                char         memBuf[96];
                std::snprintf(memBuf, sizeof(memBuf), "%s / %s (Save %s)",
                              FormatMb(s.transientPhysicalBytes).c_str(),
                              FormatMb(s.transientLogicalBytes).c_str(),
                              FormatPct(savings).c_str());
                drawKV("Physical / Logical", memBuf);
            }
            {
                char aliasBuf[96];
                std::snprintf(aliasBuf, sizeof(aliasBuf), "%u blocks | %u obj | %u heap | %llu evict",
                              s.transientHeapBlocks, s.transientObjectAliases, s.transientHeapAliases,
                              static_cast<unsigned long long>(s.transientEvictions));
                drawKV("Reuse & Blocks", aliasBuf);
            }

            drawSection("Uploads & Caches");
            {
                char upBuf[96];
                std::snprintf(upBuf, sizeof(upBuf), "%u pages | %u copies | %s",
                              s.uploadPages, s.uploadCopyPasses, FormatKb(s.uploadBytes).c_str());
                drawKV("Uploads", upBuf);
            }
            drawKV("PSO Cache", FormatCacheLine(s.psoHits, s.psoMisses));
            drawKV("RenderPass Cache", FormatCacheLine(s.renderPassHits, s.renderPassMisses));
            {
                std::string fbLine = FormatCacheLine(s.framebufferHits, s.framebufferMisses);
                fbLine += " [" + std::to_string(s.framebufferEntries) + "]";
                drawKV("Framebuffer Cache", fbLine);
            }
            {
                char descBuf[96];
                std::snprintf(descBuf, sizeof(descBuf), "Res:%u  Smp:%u  Sets:%u",
                              s.resourceDescriptorsUsed, s.samplerDescriptorsUsed, s.descriptorSetsUsed);
                drawKV("Descriptors", descBuf);
            }
        }

        context.PopClip();
        lastContentHeight = y - (body.top - scrollOffset) + theme.metrics.cellPadding;
        skin.DrawScrollbar(context, scrollTrack, lastContentHeight, scrollOffset);
    }

} // namespace sky::editor
