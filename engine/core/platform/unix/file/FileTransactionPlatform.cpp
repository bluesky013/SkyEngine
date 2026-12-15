#include "file/NativeFileOps.h"

#include <algorithm>
#include <cerrno>
#include <core/file/FileSystem.h>
#include <cstdio>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <string>
#include <sys/file.h>
#include <system_error>
#include <unistd.h>

namespace sky::impl {
    namespace {
        FileOperationStatus PosixError(const char *operation)
        {
            const int  code = errno;
            const auto kind = code == EEXIST                          ? FileOperationError::AlreadyExists
                              : code == EWOULDBLOCK || code == EAGAIN ? FileOperationError::Busy
                                                                      : FileOperationError::IOError;
            return {kind, std::string(operation) + ": " + std::generic_category().message(code)};
        }

        class NativeLock final : public IFileLock {
        public:
            explicit NativeLock(int value) : descriptor(value)
            {
            }
            ~NativeLock() override
            {
                close(descriptor);
            }

        private:
            int descriptor;
        };
    } // namespace

    FileOperationStatus WriteFileExclusive(const std::filesystem::path &resolved, std::span<const uint8_t> bytes)
    {
        const int file = open(resolved.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666);
        if (file < 0) {
            return PosixError("create exclusive file");
        }
        FileOperationStatus status;
        size_t              offset = 0;
        while (offset < bytes.size()) {
            const auto written = write(file, bytes.data() + offset, std::min<size_t>(bytes.size() - offset, std::numeric_limits<ssize_t>::max()));
            if (written < 0 && errno == EINTR) {
                continue;
            }
            if (written <= 0) {
                status = PosixError("write file");
                break;
            }
            offset += static_cast<size_t>(written);
        }
        if (status) {
            int flushed = 0;
            do {
                flushed = fsync(file);
            } while (flushed != 0 && errno == EINTR);
            if (flushed != 0) {
                status = PosixError("flush file");
            }
        }
        if (close(file) != 0 && status) {
            status = PosixError("close file");
        }
        return status;
    }

    FileOperationStatus ReplaceFileAtomic(const std::filesystem::path &source, const std::filesystem::path &destination,
                                          const NativeFileSystem &fs, const FilePath &to)
    {
        // Rename is the commit point; flush destination directory so the entry survives power loss.
        if (rename(source.c_str(), destination.c_str()) != 0) {
            return PosixError("atomic replace");
        }
        const auto parent = to.Parent();
        return fs.FlushDirectory(parent.GetStr().empty() ? FilePath(".") : parent);
    }

    FileOperationStatus InstallFileNoReplace(const std::filesystem::path &source, const std::filesystem::path &destination)
    {
        if (link(source.c_str(), destination.c_str()) != 0) {
            return PosixError("exclusive file installation");
        }
        // Publication precedes staging cleanup; never remove the final name when cleanup fails.
        return unlink(source.c_str()) == 0 ? FileOperationStatus{} : PosixError("remove installed staging file");
    }

    FileOperationStatus FlushFile(const std::filesystem::path &resolved)
    {
        const int file = open(resolved.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        if (file < 0) {
            return PosixError("open existing file for flush");
        }
        int flushed = 0;
        do {
            flushed = fsync(file);
        } while (flushed != 0 && errno == EINTR);
        auto status = flushed == 0 ? FileOperationStatus{} : PosixError("flush existing file");
        if (close(file) != 0 && status) {
            status = PosixError("close flushed file");
        }
        return status;
    }

    FileOperationStatus FlushDirectory(const std::filesystem::path &resolved)
    {
        const int directory = open(resolved.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (directory < 0) {
            return PosixError("open directory for flush");
        }
        int flushed = 0;
        do {
            flushed = fsync(directory);
        } while (flushed != 0 && errno == EINTR);
        auto status = flushed == 0 ? FileOperationStatus{} : PosixError("flush directory");
        if (close(directory) != 0 && status) {
            status = PosixError("close flushed directory");
        }
        return status;
    }

    FileOperationStatus AcquireFileLock(const std::filesystem::path &resolved, FileLockPtr &out)
    {
        const int file = open(resolved.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (file < 0) {
            return PosixError("open lock file");
        }
        if (flock(file, LOCK_EX | LOCK_NB) != 0) {
            const auto status = PosixError("acquire file lock");
            close(file);
            return status;
        }
        out = std::make_unique<NativeLock>(file);
        return {};
    }

} // namespace sky::impl
