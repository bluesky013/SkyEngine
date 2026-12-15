//
// Created on 2026/12/14.
//

#pragma once

#include <core/environment/Singleton.h>
#include <core/file/FileSystem.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace sky::editor {

    // Private sandbox UI icon cache (replaces Framework DerivedDataCache for editor icons).
    class UiIconCache : public sky::Singleton<UiIconCache> {
    public:
        static constexpr uint32_t MAX_ICON_DIM = 2048;

        using SvgRasterizerFn = std::function<bool(const std::vector<uint8_t> &svgBytes, uint32_t width, uint32_t height, std::vector<uint8_t> &outRgba)>;

        UiIconCache()           = default;
        ~UiIconCache() override = default;

        void SetRoot(const std::string &dir);
        void SetSvgRasterizer(SvgRasterizerFn fn, uint32_t version = 1);

        bool FetchSvgRgba(const std::vector<uint8_t> &svgBytes, uint32_t width, uint32_t height, std::vector<uint8_t> &outRgba);

    private:
        mutable std::mutex       mutex;
        std::string              rootDir;
        sky::NativeFileSystemPtr rootFs;
        SvgRasterizerFn          rasterizer;
        uint32_t                 rasterizerVersion = 1;
    };

} // namespace sky::editor
