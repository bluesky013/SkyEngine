#include <core/file/FileSystem.h>

#include "file/NativeFileOps.h"

#include <algorithm>
#include <filesystem>

namespace sky {
    namespace {
        FileOperationStatus ResolvePath(const FilePath &root, const FilePath &path, std::filesystem::path &out, bool allowRoot = false)
        {
            const std::filesystem::path base(root.GetStr());
            const std::filesystem::path input(path.GetStr());
            const auto                  resolved = (input.is_absolute() ? input : base / input).lexically_normal();
            const auto                  relative = resolved.lexically_relative(base);
            if (path.GetStr().empty() || relative.empty() || (!allowRoot && relative == ".") || relative.is_absolute() ||
                std::any_of(relative.begin(), relative.end(), [](const auto &part) { return part == ".."; }) ||
                path.GetStr().find('\0') != std::string::npos) {
                return {FileOperationError::InvalidPath, "transaction path must name a file inside its filesystem"};
            }
            out = resolved;
            return {};
        }

        FileOperationStatus PreparePath(const FilePath &root, const FilePath &path, std::filesystem::path &out)
        {
            if (const auto status = ResolvePath(root, path, out); !status) {
                return status;
            }
            std::error_code error;
            std::filesystem::create_directories(out.parent_path(), error);
            return error ? FileOperationStatus{FileOperationError::IOError, error.message()} : FileOperationStatus{};
        }

        FileOperationStatus CheckOwnedParents(const FilePath &root, const std::filesystem::path &path)
        {
            auto       current  = std::filesystem::path(root.GetStr());
            const auto relative = path.lexically_relative(current);
            const auto check    = [](const std::filesystem::path &directory) -> FileOperationStatus {
                std::error_code error;
                const auto      status = std::filesystem::symlink_status(directory, error);
                if (error == std::errc::no_such_file_or_directory)
                    return {};
                if (error)
                    return {FileOperationError::IOError, error.message()};
                return std::filesystem::is_directory(status)
                              ? FileOperationStatus{}
                              : FileOperationStatus{FileOperationError::InvalidPath, "transaction ancestors must be directories, not symbolic links"};
            };
            if (const auto status = check(current); !status)
                return status;
            for (const auto &part : relative.parent_path()) {
                if (part == ".")
                    continue;
                current /= part;
                if (const auto status = check(current); !status)
                    return status;
            }
            return {};
        }
    } // namespace

    FileOperationStatus NativeFileSystem::WriteFileExclusive(const FilePath &path, std::span<const uint8_t> bytes) const
    {
        std::filesystem::path resolved;
        if (const auto status = ResolvePath(fsRoot, path, resolved); !status)
            return status;
        if (const auto status = CheckOwnedParents(fsRoot, resolved); !status)
            return status;
        if (const auto status = PreparePath(fsRoot, path, resolved); !status) {
            return status;
        }
        return impl::WriteFileExclusive(resolved, bytes);
    }

    FileOperationStatus NativeFileSystem::ReplaceFileAtomic(const FilePath &from, const FilePath &to) const
    {
        std::filesystem::path source, destination;
        if (const auto status = ResolvePath(fsRoot, from, source); !status) {
            return status;
        }
        if (const auto status = CheckOwnedParents(fsRoot, source); !status) {
            return status;
        }
        if (const auto status = ResolvePath(fsRoot, to, destination); !status) {
            return status;
        }
        if (const auto status = CheckOwnedParents(fsRoot, destination); !status) {
            return status;
        }
        if (const auto status = PreparePath(fsRoot, to, destination); !status) {
            return status;
        }
        if (source == destination) {
            return {FileOperationError::InvalidPath, "atomic replacement requires distinct files"};
        }
        return impl::ReplaceFileAtomic(source, destination, *this, to);
    }

    FileOperationStatus NativeFileSystem::InstallFileNoReplace(const FilePath &from, const FilePath &to) const
    {
        std::filesystem::path source, destination;
        if (const auto status = ResolvePath(fsRoot, from, source); !status)
            return status;
        if (const auto status = ResolvePath(fsRoot, to, destination); !status)
            return status;
        if (source == destination)
            return {FileOperationError::InvalidPath, "exclusive installation requires distinct files"};
        if (const auto status = CheckOwnedParents(fsRoot, source); !status)
            return status;
        if (const auto status = CheckOwnedParents(fsRoot, destination); !status)
            return status;
        std::error_code error;
        const auto      sourceStatus = std::filesystem::symlink_status(source, error);
        if (error)
            return {FileOperationError::IOError, error.message()};
        if (!std::filesystem::is_regular_file(sourceStatus))
            return {FileOperationError::InvalidPath, "exclusive installation requires a regular staging file"};
        if (const auto status = PreparePath(fsRoot, to, destination); !status)
            return status;
        return impl::InstallFileNoReplace(source, destination);
    }

    FileOperationStatus NativeFileSystem::FlushFile(const FilePath &path) const
    {
        std::filesystem::path resolved;
        if (const auto status = ResolvePath(fsRoot, path, resolved); !status)
            return status;
        if (const auto status = CheckOwnedParents(fsRoot, resolved); !status)
            return status;
        std::error_code error;
        const auto      fileStatus = std::filesystem::symlink_status(resolved, error);
        if (error)
            return {FileOperationError::IOError, error.message()};
        if (!std::filesystem::is_regular_file(fileStatus))
            return {FileOperationError::InvalidPath, "file flush requires a regular file, not a directory or symbolic link"};
        return impl::FlushFile(resolved);
    }

    FileOperationStatus NativeFileSystem::FlushDirectory(const FilePath &path) const
    {
        std::filesystem::path resolved;
        if (const auto status = ResolvePath(fsRoot, path, resolved, true); !status)
            return status;
        if (const auto status = CheckOwnedParents(fsRoot, resolved); !status)
            return status;
        std::error_code error;
        const auto      directoryStatus = std::filesystem::symlink_status(resolved, error);
        if (error)
            return {FileOperationError::IOError, error.message()};
        if (!std::filesystem::is_directory(directoryStatus))
            return {FileOperationError::InvalidPath, "directory flush requires a directory, not a file or symbolic link"};
        return impl::FlushDirectory(resolved);
    }

    FileOperationStatus NativeFileSystem::RemoveFile(const FilePath &path) const
    {
        std::filesystem::path resolved;
        if (const auto status = ResolvePath(fsRoot, path, resolved); !status) {
            return status;
        }
        std::error_code error;
        if (std::filesystem::is_directory(resolved, error)) {
            return {FileOperationError::InvalidPath, "file removal does not accept directories"};
        }
        error.clear();
        std::filesystem::remove(resolved, error);
        return error ? FileOperationStatus{FileOperationError::IOError, error.message()} : FileOperationStatus{};
    }

    FileOperationStatus NativeFileSystem::AcquireFileLock(const FilePath &path, FileLockPtr &out) const
    {
        std::filesystem::path resolved;
        if (const auto status = ResolvePath(fsRoot, path, resolved); !status)
            return status;
        if (const auto status = CheckOwnedParents(fsRoot, resolved); !status)
            return status;
        if (const auto status = PreparePath(fsRoot, path, resolved); !status) {
            return status;
        }
        std::error_code error;
        const auto      lockStatus = std::filesystem::symlink_status(resolved, error);
        if (error && error != std::errc::no_such_file_or_directory)
            return {FileOperationError::IOError, error.message()};
        if (!error && std::filesystem::exists(lockStatus) && !std::filesystem::is_regular_file(lockStatus))
            return {FileOperationError::InvalidPath, "lock path must be a regular file, not a directory or symbolic link"};
        return impl::AcquireFileLock(resolved, out);
    }
} // namespace sky
