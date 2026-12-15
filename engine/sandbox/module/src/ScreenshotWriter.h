#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sky::editor {
    // Writes a top-down RGBA8 readback as a PNG.
    bool WriteScreenshotPng(const std::string &path, uint32_t width, uint32_t height, const std::vector<uint8_t> &rgba);

    // Encodes a top-down RGBA8 readback into a base64 PNG string (downscaling if width exceeds maxWidth).
    bool EncodeScreenshotPngBase64(uint32_t                    width,
                                   uint32_t                    height,
                                   const std::vector<uint8_t> &rgba,
                                   uint32_t                    maxWidth,
                                   std::string                &outBase64,
                                   uint32_t                   &outWidth,
                                   uint32_t                   &outHeight);
} // namespace sky::editor
