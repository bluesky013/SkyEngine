#include "ScreenshotWriter.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <cstring>

namespace sky::editor {
namespace {

    void AppendPngBytes(void *context, void *data, int size)
    {
        if (context == nullptr || data == nullptr || size <= 0) {
            return;
        }
        auto       *out   = static_cast<std::vector<uint8_t> *>(context);
        const auto *bytes = static_cast<const uint8_t *>(data);
        out->insert(out->end(), bytes, bytes + size);
    }

    std::string EncodeBase64(const std::vector<uint8_t> &bytes)
    {
        static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string           out;
        out.reserve(((bytes.size() + 2u) / 3u) * 4u);

        size_t i = 0;
        while (i + 2u < bytes.size()) {
            const uint32_t n = (static_cast<uint32_t>(bytes[i]) << 16) |
                               (static_cast<uint32_t>(bytes[i + 1]) << 8) |
                               static_cast<uint32_t>(bytes[i + 2]);
            out.push_back(kTable[(n >> 18) & 0x3Fu]);
            out.push_back(kTable[(n >> 12) & 0x3Fu]);
            out.push_back(kTable[(n >> 6) & 0x3Fu]);
            out.push_back(kTable[n & 0x3Fu]);
            i += 3u;
        }
        if (i < bytes.size()) {
            const uint32_t b0 = bytes[i];
            const uint32_t b1 = (i + 1u < bytes.size()) ? bytes[i + 1u] : 0u;
            const uint32_t n  = (b0 << 16) | (b1 << 8);
            out.push_back(kTable[(n >> 18) & 0x3Fu]);
            out.push_back(kTable[(n >> 12) & 0x3Fu]);
            out.push_back((i + 1u < bytes.size()) ? kTable[(n >> 6) & 0x3Fu] : '=');
            out.push_back('=');
        }
        return out;
    }

} // namespace

    bool WriteScreenshotPng(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint8_t> &rgba)
    {
        if (width == 0u || height == 0u || rgba.size() < static_cast<std::size_t>(width) * height * 4u) {
            return false;
        }
        return stbi_write_png(path.c_str(), int(width), int(height), 4, rgba.data(), int(width * 4u)) != 0;
    }

    bool EncodeScreenshotPngBase64(uint32_t                    width,
                                   uint32_t                    height,
                                   const std::vector<uint8_t> &rgba,
                                   uint32_t                    maxWidth,
                                   std::string                &outBase64,
                                   uint32_t                   &outWidth,
                                   uint32_t                   &outHeight)
    {
        outBase64.clear();
        outWidth  = 0;
        outHeight = 0;
        if (width == 0u || height == 0u || rgba.size() < static_cast<std::size_t>(width) * height * 4u) {
            return false;
        }

        uint32_t             targetW = width;
        uint32_t             targetH = height;
        std::vector<uint8_t> resized;
        const uint8_t       *srcPtr = rgba.data();

        if (maxWidth > 0u && width > maxWidth) {
            targetW = maxWidth;
            targetH = std::max<uint32_t>(1u, static_cast<uint32_t>((static_cast<uint64_t>(height) * targetW) / width));
            resized.resize(static_cast<size_t>(targetW) * targetH * 4u);
            for (uint32_t y = 0; y < targetH; ++y) {
                const uint32_t sy = std::min<uint32_t>(height - 1u, static_cast<uint32_t>((static_cast<uint64_t>(y) * height) / targetH));
                for (uint32_t x = 0; x < targetW; ++x) {
                    const uint32_t sx = std::min<uint32_t>(width - 1u, static_cast<uint32_t>((static_cast<uint64_t>(x) * width) / targetW));
                    std::memcpy(&resized[(static_cast<size_t>(y) * targetW + x) * 4u],
                                &rgba[(static_cast<size_t>(sy) * width + sx) * 4u], 4u);
                }
            }
            srcPtr = resized.data();
        }

        std::vector<uint8_t> pngBytes;
        pngBytes.reserve(static_cast<size_t>(targetW) * targetH);
        if (stbi_write_png_to_func(&AppendPngBytes, &pngBytes, int(targetW), int(targetH), 4, srcPtr, int(targetW * 4u)) == 0) {
            return false;
        }

        outBase64 = EncodeBase64(pngBytes);
        outWidth  = targetW;
        outHeight = targetH;
        return !outBase64.empty();
    }

} // namespace sky::editor
