#include "file/NativeFileOps.h"

#include <algorithm>
#include <memory>
#include <string>
#include <system_error>
#include <windows.h>

namespace sky::impl {
    namespace {
        FileOperationStatus WinError(const char *operation, DWORD code = GetLastError())
        {
            const auto kind = code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS         ? FileOperationError::AlreadyExists
                              : code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION ? FileOperationError::Busy
                                                                                                : FileOperationError::IOError;
            return {kind, std::string(operation) + ": " + std::system_category().message(static_cast<int>(code))};
        }

        class NativeLock final : public IFileLock {
        public:
            explicit NativeLock(HANDLE value) : handle(value)
            {
            }
            ~NativeLock() override
            {
                CloseHandle(handle);
            }

        private:
            HANDLE handle;
        };
    } // namespace

    FileOperationStatus WriteFileExclusive(const std::filesystem::path &resolved, std::span<const uint8_t> bytes)
    {
        const HANDLE file = CreateFileW(resolved.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return WinError("create exclusive file");
        }
        FileOperationStatus status;
        size_t              offset = 0;
        while (offset < bytes.size()) {
            const auto size    = static_cast<DWORD>((std::min)(bytes.size() - offset, static_cast<size_t>(MAXDWORD)));
            DWORD      written = 0;
            if (!WriteFile(file, bytes.data() + offset, size, &written, nullptr) || written != size) {
                status = WinError("write file");
                break;
            }
            offset += written;
        }
        if (status && !FlushFileBuffers(file)) {
            status = WinError("flush file");
        }
        if (!CloseHandle(file) && status) {
            status = WinError("close file");
        }
        return status;
    }

    FileOperationStatus ReplaceFileAtomic(const std::filesystem::path &source, const std::filesystem::path &destination,
                                          const NativeFileSystem & /*fs*/, const FilePath & /*to*/)
    {
        return MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)
                   ? FileOperationStatus{}
                   : WinError("atomic replace");
    }

    FileOperationStatus InstallFileNoReplace(const std::filesystem::path &source, const std::filesystem::path &destination)
    {
        return MoveFileExW(source.c_str(), destination.c_str(), 0) ? FileOperationStatus{} : WinError("exclusive file installation");
    }

    FileOperationStatus FlushFile(const std::filesystem::path &resolved)
    {
        const HANDLE file = CreateFileW(resolved.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return WinError("open existing file for flush");
        }
        auto status = FlushFileBuffers(file) ? FileOperationStatus{} : WinError("flush existing file");
        if (!CloseHandle(file) && status) {
            status = WinError("close flushed file");
        }
        return status;
    }

    FileOperationStatus FlushDirectory(const std::filesystem::path & /*resolved*/)
    {
        return {FileOperationError::Unsupported, "directory flush has not been established for this platform"};
    }

    FileOperationStatus AcquireFileLock(const std::filesystem::path &resolved, FileLockPtr &out)
    {
        const HANDLE file = CreateFileW(resolved.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return WinError("acquire file lock");
        }
        out = std::make_unique<NativeLock>(file);
        return {};
    }

} // namespace sky::impl
