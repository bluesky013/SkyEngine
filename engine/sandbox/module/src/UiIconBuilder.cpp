//
// Created on 2026/10/05.
//

#include <editor/sandbox/UiIconBuilder.h>

#include <editor/core/resource/UiIconCache.h>

#include <algorithm>
#include <string>
#include <vector>

#define NANOSVG_IMPLEMENTATION
#include <nanosvg/nanosvg.h>
#define NANOSVGRAST_IMPLEMENTATION
#include <nanosvg/nanosvgrast.h>

namespace sky::editor {

    namespace {

        bool RasterizeSvgToRgba(const std::vector<uint8_t> &source, uint32_t dstW, uint32_t dstH, std::vector<uint8_t> &out)
        {
            if (source.empty() || dstW == 0 || dstH == 0 || dstW > UiIconCache::MAX_ICON_DIM || dstH > UiIconCache::MAX_ICON_DIM) {
                return false;
            }
            std::string svg(source.begin(), source.end());
            NSVGimage  *image = nsvgParse(svg.data(), "px", 96.0f);
            if (image == nullptr) {
                return false;
            }

            const float srcW = image->width;
            const float srcH = image->height;
            if (srcW <= 0.0f || srcH <= 0.0f) {
                nsvgDelete(image);
                return false;
            }

            NSVGrasterizer *rast = nsvgCreateRasterizer();
            if (rast == nullptr) {
                nsvgDelete(image);
                return false;
            }

            const float scale = std::min(static_cast<float>(dstW) / srcW, static_cast<float>(dstH) / srcH);
            const float tx    = (static_cast<float>(dstW) - srcW * scale) * 0.5f;
            const float ty    = (static_cast<float>(dstH) - srcH * scale) * 0.5f;

            out.assign(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u, 0);
            nsvgRasterize(rast, image, tx, ty, scale, out.data(), static_cast<int>(dstW), static_cast<int>(dstH), static_cast<int>(dstW * 4u));
            nsvgDeleteRasterizer(rast);
            nsvgDelete(image);
            return true;
        }

    } // namespace

    void InstallUiIconBuilder()
    {
        UiIconCache::Get()->SetSvgRasterizer(&RasterizeSvgToRgba, 2);
    }

} // namespace sky::editor
