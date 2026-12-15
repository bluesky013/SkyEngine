#pragma once

#include <core/file/FileTransaction.h>
#include <cstdint>
#include <filesystem>
#include <span>

namespace sky {
    class FilePath;
    class NativeFileSystem;
} // namespace sky

namespace sky::impl {

    FileOperationStatus WriteFileExclusive(const std::filesystem::path &resolved, std::span<const uint8_t> bytes);
    FileOperationStatus ReplaceFileAtomic(const std::filesystem::path &source, const std::filesystem::path &destination,
                                          const NativeFileSystem &fs, const FilePath &to);
    FileOperationStatus InstallFileNoReplace(const std::filesystem::path &source, const std::filesystem::path &destination);
    FileOperationStatus FlushFile(const std::filesystem::path &resolved);
    FileOperationStatus FlushDirectory(const std::filesystem::path &resolved);
    FileOperationStatus AcquireFileLock(const std::filesystem::path &resolved, FileLockPtr &out);

} // namespace sky::impl
