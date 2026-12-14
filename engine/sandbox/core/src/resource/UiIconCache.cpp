//
// Created on 2026/12/14.
//

#include <editor/core/resource/UiIconCache.h>

#include <core/file/FileSystem.h>
#include <core/hash/Sha256.h>
#include <core/util/Uuid.h>

#include <cstdio>
#include <filesystem>
#include <span>

namespace sky::editor {

    namespace {

        void AppendU32(std::vector<uint8_t> &dst, uint32_t value)
        {
            dst.push_back(static_cast<uint8_t>(value & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));
            dst.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));
        }

        std::string HexDigest(const std::array<uint8_t, 32> &digest)
        {
            static constexpr char kHex[] = "0123456789abcdef";
            std::string           out;
            out.reserve(64);
            for (uint8_t b : digest) {
                out.push_back(kHex[(b >> 4) & 0x0Fu]);
                out.push_back(kHex[b & 0x0Fu]);
            }
            return out;
        }

        std::string BuildIconCacheKey(const std::vector<uint8_t> &svgBytes, uint32_t width, uint32_t height, uint32_t version)
        {
            std::vector<uint8_t> keyInput;
            keyInput.reserve(svgBytes.size() + 32);
            const char tag[] = "SKY_UI_ICON_V1";
            keyInput.insert(keyInput.end(), tag, tag + sizeof(tag) - 1);
            AppendU32(keyInput, version);
            AppendU32(keyInput, width);
            AppendU32(keyInput, height);
            AppendU32(keyInput, static_cast<uint32_t>(svgBytes.size()));
            keyInput.insert(keyInput.end(), svgBytes.begin(), svgBytes.end());
            return HexDigest(sky::Sha256(std::span<const uint8_t>(keyInput.data(), keyInput.size())));
        }

    } // namespace

    void UiIconCache::SetRoot(const std::string &dir)
    {
        std::lock_guard<std::mutex> lock(mutex);
        rootDir = dir;
        rootFs  = dir.empty() ? sky::NativeFileSystemPtr{} : sky::NativeFileSystemPtr(new sky::NativeFileSystem(sky::FilePath(dir)));
    }

    void UiIconCache::SetSvgRasterizer(SvgRasterizerFn fn, uint32_t version)
    {
        std::lock_guard<std::mutex> lock(mutex);
        rasterizer        = std::move(fn);
        rasterizerVersion = version;
    }

    bool UiIconCache::FetchSvgRgba(const std::vector<uint8_t> &svgBytes, uint32_t width, uint32_t height, std::vector<uint8_t> &outRgba)
    {
        if (svgBytes.empty() || width == 0 || height == 0 || width > MAX_ICON_DIM || height > MAX_ICON_DIM) {
            return false;
        }

        const size_t expectedBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;

        std::string              cacheRoot;
        sky::NativeFileSystemPtr cacheFs;
        SvgRasterizerFn          rastFn;
        uint32_t                 version = 1;
        {
            std::lock_guard<std::mutex> lock(mutex);
            cacheRoot = rootDir;
            cacheFs   = rootFs;
            rastFn    = rasterizer;
            version   = rasterizerVersion;
        }

        const std::string key = BuildIconCacheKey(svgBytes, width, height, version);
        const sky::FilePath relPath("ui-icons/" + key.substr(0, 2) + "/" + key + ".rgba");

        if (cacheFs) {
            if (auto file = cacheFs->OpenFile(relPath)) {
                std::vector<uint8_t> cached;
                if (file->ReadBin(cached) && cached.size() == expectedBytes) {
                    outRgba = std::move(cached);
                    return true;
                }
            }
        }

        if (!rastFn) {
            return false;
        }

        std::vector<uint8_t> produced;
        if (!rastFn(svgBytes, width, height, produced) || produced.size() != expectedBytes) {
            return false;
        }

        if (cacheFs && !cacheRoot.empty()) {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(cacheRoot) / "ui-icons" / key.substr(0, 2), ec);
            if (!ec) {
                const sky::FilePath tmpPath("ui-icons/" + key.substr(0, 2) + "/" + key + "." + sky::Uuid::Create().ToString() + ".tmp");
                if (const auto written = cacheFs->WriteFileExclusive(tmpPath, produced); written) {
                    if (!cacheFs->ReplaceFileAtomic(tmpPath, relPath)) {
                        cacheFs->RemoveFile(tmpPath);
                    }
                } else if (written.error != sky::FileOperationError::AlreadyExists && cacheFs->FileExist(tmpPath)) {
                    cacheFs->RemoveFile(tmpPath);
                }
            }
        }

        outRgba = std::move(produced);
        return true;
    }

} // namespace sky::editor
