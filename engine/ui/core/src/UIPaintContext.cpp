//
// Created on 2026/09/19.
//

#include <ui/UIPaintContext.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ui/UIGeometry.h>
#include <utility>

namespace sky::ui {

    void UIPaintContext::Begin(const UIRect &surfaceRect)
    {
        drawData.Clear();
        clipStack.clear();
        clipStack.push_back(surfaceRect);

        transform = UI2DTransform::Identity();
        transformStack.clear();
        opacity = 1.0f;
        opacityStack.clear();
    }

    void UIPaintContext::PushTransform(const UI2DTransform &local)
    {
        transformStack.push_back(transform);
        transform = transform * local;
    }

    void UIPaintContext::PopTransform()
    {
        if (!transformStack.empty()) {
            transform = transformStack.back();
            transformStack.pop_back();
        }
    }

    void UIPaintContext::PushOpacity(float local)
    {
        opacityStack.push_back(opacity);
        opacity *= local;
    }

    void UIPaintContext::PopOpacity()
    {
        if (!opacityStack.empty()) {
            opacity = opacityStack.back();
            opacityStack.pop_back();
        }
    }

    void UIPaintContext::PushClip(const UIRect &rect)
    {
        clipStack.push_back(UIRect::Intersect(clipStack.back(), TransformRect(rect, transform)));
    }

    void UIPaintContext::PopClip()
    {
        if (clipStack.size() > 1) {
            clipStack.pop_back();
        }
    }

    void UIPaintContext::AddRect(const UIRect &rect, uint32_t color)
    {
        AddQuad(rect, UIRect{}, UI_INVALID_TEXTURE, color, -1.0f);
    }

    namespace {
        constexpr double kMaxSdfExtent = 131072.0;

        struct ClipVertex {
            double x = 0.0;
            double y = 0.0;
            double u = 0.0;
            double v = 0.0;
        };

        struct SdfParams {
            float centerX = 0.f;
            float centerY = 0.f;
            float halfX   = 0.f;
            float halfY   = 0.f;
            float radius  = 0.f;
        };

        struct SdfAxis {
            double center = 0.0;
            double half   = 0.0;
        };

        bool IsFiniteRect(const UIRect &rect) noexcept
        {
            return std::isfinite(rect.left) && std::isfinite(rect.top) && std::isfinite(rect.right) && std::isfinite(rect.bottom);
        }

        size_t ClipPolygonToRect(std::array<ClipVertex, 8> &points, size_t count, const UIRect &clip)
        {
            const std::array<double, 4> edges{clip.left, clip.right, clip.top, clip.bottom};
            for (size_t edge = 0; edge < edges.size() && count; ++edge) {
                std::array<ClipVertex, 8> clipped{};
                size_t                    nextCount = 0;
                const bool                isX       = edge < 2;
                const bool                isMin     = (edge % 2) == 0;
                const double              bound     = edges[edge];
                const auto                coord     = [&](const ClipVertex &point) { return isX ? point.x : point.y; };
                const auto                inside    = [&](const ClipVertex &point) { return isMin ? coord(point) >= bound : coord(point) <= bound; };
                auto                      previous  = points[count - 1];
                bool                      previousInside = inside(previous);
                for (size_t i = 0; i < count; ++i) {
                    const auto current       = points[i];
                    const bool currentInside = inside(current);
                    if (previousInside != currentInside && nextCount < clipped.size()) {
                        const double denom = coord(current) - coord(previous);
                        const double t     = denom != 0.0 ? (bound - coord(previous)) / denom : 0.0;
                        ClipVertex   hit{};
                        hit.x                = isX ? bound : previous.x + t * (current.x - previous.x);
                        hit.y                = isX ? previous.y + t * (current.y - previous.y) : bound;
                        hit.u                = previous.u + t * (current.u - previous.u);
                        hit.v                = previous.v + t * (current.v - previous.v);
                        clipped[nextCount++] = hit;
                    }
                    if (currentInside && nextCount < clipped.size())
                        clipped[nextCount++] = current;
                    previous       = current;
                    previousInside = currentInside;
                }
                points = clipped;
                count  = nextCount;
            }
            return count;
        }

        size_t TransformAndClipQuad(const std::array<ClipVertex, 4> &localQuad,
                                    const UI2DTransform             &transform,
                                    const UIRect                    &surface,
                                    const UIRect                    &clip,
                                    std::array<ClipVertex, 8>       &outPoints)
        {
            float minX = 0.f, maxX = 0.f, minY = 0.f, maxY = 0.f;
            for (size_t i = 0; i < 4; ++i) {
                float x = static_cast<float>(localQuad[i].x);
                float y = static_cast<float>(localQuad[i].y);
                transform.Apply(x, y);
                if (!std::isfinite(x) || !std::isfinite(y))
                    return 0;
                if (i == 0) {
                    minX = maxX = x;
                    minY = maxY = y;
                } else {
                    minX = std::min(minX, x);
                    maxX = std::max(maxX, x);
                    minY = std::min(minY, y);
                    maxY = std::max(maxY, y);
                }
                outPoints[i] = {x, y, localQuad[i].u, localQuad[i].v};
            }
            if (UIRect::Intersect({minX, minY, maxX, maxY}, clip).IsEmpty())
                return 0;
            const bool withinSurface = minX >= surface.left && maxX <= surface.right && minY >= surface.top && maxY <= surface.bottom;
            if (withinSurface)
                return 4;
            const size_t count = ClipPolygonToRect(outPoints, 4, clip);
            return count >= 3 ? count : 0;
        }

        void SampleUvBounds(const std::array<ClipVertex, 8> &points, size_t count, double &minU, double &maxU, double &minV, double &maxV)
        {
            minU = maxU = points[0].u;
            minV = maxV = points[0].v;
            for (size_t i = 1; i < count; ++i) {
                minU = std::min(minU, points[i].u);
                maxU = std::max(maxU, points[i].u);
                minV = std::min(minV, points[i].v);
                maxV = std::max(maxV, points[i].v);
            }
        }

        bool FitSdfAxis(double lo, double hi, double minSample, double maxSample, double pad, double minHalf, bool window, SdfAxis &out)
        {
            if (window) {
                lo = std::max(lo, minSample - pad);
                hi = std::min(hi, maxSample + pad);
            }
            const double center = (lo + hi) * 0.5;
            const double half   = std::clamp((hi - lo) * 0.5, minHalf, kMaxSdfExtent);
            if (!std::isfinite(center) || !std::isfinite(half) || std::abs(minSample - center) > kMaxSdfExtent ||
                std::abs(maxSample - center) > kMaxSdfExtent)
                return false;
            out = {center, half};
            return true;
        }

        uint32_t EmitConvexPolygon(UIDrawData &drawData,
                                   const std::array<ClipVertex, 8> &points,
                                   size_t count,
                                   uint32_t shadedColor,
                                   const SdfParams &sdf,
                                   double uShift = 0.0)
        {
            const auto base      = static_cast<uint32_t>(drawData.vertices.size());
            const auto indexBase = static_cast<uint32_t>(drawData.indices.size());
            drawData.vertices.reserve(drawData.vertices.size() + count);
            drawData.indices.reserve(drawData.indices.size() + (count - 2) * 3);
            for (size_t i = 0; i < count; ++i) {
                UIVertex vert{};
                vert.x            = static_cast<float>(points[i].x);
                vert.y            = static_cast<float>(points[i].y);
                vert.u            = static_cast<float>(points[i].u - uShift);
                vert.v            = static_cast<float>(points[i].v);
                vert.color        = shadedColor;
                vert.roundCenterX = sdf.centerX;
                vert.roundCenterY = sdf.centerY;
                vert.roundHalfX   = sdf.halfX;
                vert.roundHalfY   = sdf.halfY;
                vert.roundRadius  = sdf.radius;
                drawData.vertices.push_back(vert);
            }
            for (uint32_t i = 1; i + 1 < count; ++i) {
                drawData.indices.push_back(base);
                drawData.indices.push_back(base + i);
                drawData.indices.push_back(base + i + 1);
            }
            return indexBase;
        }
    } // namespace

    void UIPaintContext::AddTriangle(float x0, float y0, float x1, float y1, float x2, float y2, uint32_t color)
    {
        transform.Apply(x0, y0);
        transform.Apply(x1, y1);
        transform.Apply(x2, y2);
        const auto &clip = clipStack.back();
        if (clip.IsEmpty())
            return;
        // Scissors do not bound uploaded vertices; clip finite triangles while letting invalid inputs reach snapshot validation.
        std::array<ClipVertex, 8> points{{{x0, y0, 0.0, 0.0}, {x1, y1, 0.0, 0.0}, {x2, y2, 0.0, 0.0}}};
        size_t                    count = 3;
        if (IsFiniteRect(clip) && std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1) && std::isfinite(x2) &&
            std::isfinite(y2)) {
            count = ClipPolygonToRect(points, 3, clip);
        }
        if (count < 3)
            return;
        const uint32_t indexBase = EmitConvexPolygon(drawData, points, count, ApplyOpacity(color), {});
        AppendDrawCommand(indexBase, static_cast<uint32_t>((count - 2) * 3), UI_INVALID_TEXTURE, false);
    }

    void UIPaintContext::AddTexturedQuad(const UIRect &rect, const UIRect &uv, UITextureId textureId, uint32_t color)
    {
        AddQuad(rect, uv, textureId, color, -1.0f);
    }

    void UIPaintContext::AddRoundedRect(const UIRect &rect, uint32_t color, float radius)
    {
        AddQuad(rect, UIRect{}, UI_INVALID_TEXTURE, color, radius);
    }

    uint32_t UIPaintContext::ApplyOpacity(uint32_t color) const
    {
        if (opacity >= 1.0f) {
            return color;
        }
        const uint32_t alpha  = (color >> 24) & 0xFF;
        const auto     scaled = static_cast<uint32_t>(static_cast<float>(alpha) * opacity + 0.5f);
        return (color & 0x00FFFFFF) | (scaled << 24);
    }

    void UIPaintContext::AppendDrawCommand(uint32_t indexOffset, uint32_t indexCount, UITextureId textureId, bool shape)
    {
        const auto &clip = clipStack.back();
        // Merge only adjacent draws; each vertex already carries its own shape parameters.
        if (!drawData.commands.empty()) {
            auto      &last = drawData.commands.back();
            const bool sameClip =
                last.clip.left == clip.left && last.clip.top == clip.top && last.clip.right == clip.right && last.clip.bottom == clip.bottom;
            if (last.textureId == textureId && last.shape == shape && sameClip &&
                static_cast<uint64_t>(last.indexOffset) + last.indexCount == indexOffset) {
                last.indexCount += indexCount;
                return;
            }
        }
        UIDrawCmd command;
        command.indexOffset = indexOffset;
        command.indexCount  = indexCount;
        command.clip        = clip;
        command.textureId   = textureId;
        command.shape       = shape;
        drawData.commands.push_back(command);
    }

    void UIPaintContext::AddQuad(const UIRect &rect, const UIRect &uv, UITextureId textureId, uint32_t color, float radius)
    {
        const UIRect &clip = clipStack.back();
        if (!IsFiniteRect(clip) || clip.IsEmpty() || !IsFiniteRect(rect) || rect.IsEmpty() || !std::isfinite(radius))
            return;
        const bool    shape  = radius >= 0.0f;
        const UIRect &drawUv = shape ? rect : uv;
        if (!IsFiniteRect(drawUv))
            return;

        const std::array<ClipVertex, 4> localQuad{{{rect.left, rect.top, drawUv.left, drawUv.top},
                                                   {rect.right, rect.top, drawUv.right, drawUv.top},
                                                   {rect.right, rect.bottom, drawUv.right, drawUv.bottom},
                                                   {rect.left, rect.bottom, drawUv.left, drawUv.bottom}}};
        std::array<ClipVertex, 8>       points{};
        const size_t                    count = TransformAndClipQuad(localQuad, transform, clipStack.front(), clip, points);
        if (count == 0)
            return;

        SdfParams sdf{};
        if (shape) {
            const double loX     = static_cast<double>(rect.left);
            const double hiX     = static_cast<double>(rect.right);
            const double loY     = static_cast<double>(rect.top);
            const double hiY     = static_cast<double>(rect.bottom);
            const double safeRad = std::clamp(static_cast<double>(radius), 0.0, kMaxSdfExtent);
            const bool   window  = (hiX - loX) * 0.5 > kMaxSdfExtent || (hiY - loY) * 0.5 > kMaxSdfExtent || std::abs(loX) > kMaxSdfExtent ||
                                 std::abs(hiX) > kMaxSdfExtent || std::abs(loY) > kMaxSdfExtent || std::abs(hiY) > kMaxSdfExtent;
            double minU = 0.0, maxU = 0.0, minV = 0.0, maxV = 0.0;
            SampleUvBounds(points, count, minU, maxU, minV, maxV);
            SdfAxis axisX{}, axisY{};
            if (!FitSdfAxis(loX, hiX, minU, maxU, safeRad + 4.0, 0.0, window, axisX) ||
                !FitSdfAxis(loY, hiY, minV, maxV, safeRad + 4.0, 0.0, window, axisY))
                return;
            sdf = {static_cast<float>(axisX.center), static_cast<float>(axisY.center), static_cast<float>(axisX.half),
                   static_cast<float>(axisY.half), static_cast<float>(safeRad)};
        }

        // Shape shaders use untransformed layout coordinates for their SDF; textured draws retain UVs.
        const uint32_t indexBase = EmitConvexPolygon(drawData, points, count, ApplyOpacity(color), sdf);
        AppendDrawCommand(indexBase, static_cast<uint32_t>((count - 2) * 3), textureId, shape);
    }

    void UIPaintContext::AddLine(float x0, float y0, float x1, float y1, float thickness, uint32_t color)
    {
        const UIRect &clip = clipStack.back();
        if (!IsFiniteRect(clip) || clip.IsEmpty() || !std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1) ||
            !std::isfinite(thickness))
            return;
        const float radius = std::max(thickness * 0.5f, 0.5f);
        const float dx = x1 - x0, dy = y1 - y0;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (!std::isfinite(length))
            return;
        const float half = length * 0.5f;
        const float dirX = length > 1e-5f ? dx / length : 1.f;
        const float dirY = length > 1e-5f ? dy / length : 0.f;
        const float nrmX = -dirY, nrmY = dirX;
        const float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        const float extX = half + radius;

        const std::array<ClipVertex, 4> localQuad{{{cx + dirX * extX + nrmX * radius, cy + dirY * extX + nrmY * radius, extX, radius},
                                                   {cx + dirX * extX - nrmX * radius, cy + dirY * extX - nrmY * radius, extX, -radius},
                                                   {cx - dirX * extX - nrmX * radius, cy - dirY * extX - nrmY * radius, -extX, -radius},
                                                   {cx - dirX * extX + nrmX * radius, cy - dirY * extX + nrmY * radius, -extX, radius}}};
        std::array<ClipVertex, 8>       points{};
        const size_t                    count = TransformAndClipQuad(localQuad, transform, clipStack.front(), clip, points);
        if (count == 0)
            return;

        double minU = 0.0, maxU = 0.0, minV = 0.0, maxV = 0.0;
        SampleUvBounds(points, count, minU, maxU, minV, maxV);
        SdfAxis axisX{};
        const double extXd = static_cast<double>(extX);
        if (!FitSdfAxis(-extXd, extXd, minU, maxU, static_cast<double>(radius) + 4.0, static_cast<double>(radius), extXd > kMaxSdfExtent, axisX) ||
            std::abs(minV) > kMaxSdfExtent || std::abs(maxV) > kMaxSdfExtent)
            return;

        const float clampedRadius = static_cast<float>(std::clamp(static_cast<double>(radius), 0.0, kMaxSdfExtent));
        // Capsule-local u/v are shifted by axisX.center so roundCenter stays zero.
        const SdfParams sdf{0.f, 0.f, static_cast<float>(axisX.half), clampedRadius, clampedRadius};
        const uint32_t  indexBase = EmitConvexPolygon(drawData, points, count, ApplyOpacity(color), sdf, axisX.center);
        AppendDrawCommand(indexBase, static_cast<uint32_t>((count - 2) * 3), UI_INVALID_TEXTURE, true);
    }

} // namespace sky::ui
