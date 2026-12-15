#include <core/file/FileSystem.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <windows.h>

namespace sky {

    struct NativeFile::PlatformHandle {
        HANDLE handle = INVALID_HANDLE_VALUE;

        ~PlatformHandle()
        {
            if (handle != INVALID_HANDLE_VALUE) {
                CloseHandle(handle);
                handle = INVALID_HANDLE_VALUE;
            }
        }
    };

    NativeFile::NativeFile(const FilePath &path) : filePath(path)
    {
    }

    NativeFile::~NativeFile() = default;

    bool NativeFile::EnsureReadHandle() const
    {
        std::lock_guard<std::mutex> lock(handleMutex);
        if (platformHandle != nullptr) {
            return true;
        }
        const std::filesystem::path nativePath(filePath.GetStr());
        HANDLE handle = CreateFileW(nativePath.c_str(),
                                    GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr,
                                    OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                                    nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            return false;
        }
        auto owned     = std::make_unique<PlatformHandle>();
        owned->handle  = handle;
        platformHandle = std::move(owned);
        return true;
    }

    bool NativeFile::QueryHandleSize(uint64_t &outSize) const
    {
        LARGE_INTEGER size{};
        if (!GetFileSizeEx(platformHandle->handle, &size) || size.QuadPart < 0) {
            return false;
        }
        outSize = static_cast<uint64_t>(size.QuadPart);
        return true;
    }

    FileReadResult NativeFile::ReadRangeFromHandle(uint64_t offset, uint64_t size, uint8_t *out) const
    {
        // FILE_FLAG_OVERLAPPED + per-call event enables true concurrent positional reads on the shared handle.
        HANDLE eventHandle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (eventHandle == nullptr) {
            return {FileReadError::IOError, 0};
        }
        struct EventGuard {
            HANDLE h;
            ~EventGuard()
            {
                CloseHandle(h);
            }
        } eventGuard{eventHandle};

        uint64_t totalRead = 0;
        while (totalRead < size) {
            const uint64_t curOffset = offset + totalRead;
            const DWORD    chunk     = static_cast<DWORD>((std::min)<uint64_t>(size - totalRead, 64ULL * 1024ULL * 1024ULL));
            ResetEvent(eventHandle);
            OVERLAPPED ov{};
            ov.Offset     = static_cast<DWORD>(curOffset & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>((curOffset >> 32) & 0xFFFFFFFFULL);
            ov.hEvent     = eventHandle;
            DWORD bytes   = 0;
            if (!ReadFile(platformHandle->handle, out + totalRead, chunk, &bytes, &ov)) {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    if (!GetOverlappedResult(platformHandle->handle, &ov, &bytes, TRUE)) {
                        const DWORD ovErr = GetLastError();
                        if (ovErr == ERROR_HANDLE_EOF) {
                            return {FileReadError::ShortRead, totalRead};
                        }
                        return {FileReadError::IOError, totalRead};
                    }
                } else if (err == ERROR_HANDLE_EOF) {
                    return {FileReadError::ShortRead, totalRead};
                } else {
                    return {FileReadError::IOError, totalRead};
                }
            }
            if (bytes == 0) {
                return {FileReadError::ShortRead, totalRead};
            }
            totalRead += bytes;
        }
        return {FileReadError::None, totalRead};
    }

} // namespace sky
