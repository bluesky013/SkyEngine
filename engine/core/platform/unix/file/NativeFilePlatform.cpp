#include <core/file/FileSystem.h>

#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>

namespace sky {

    struct NativeFile::PlatformHandle {
        int fd = -1;

        ~PlatformHandle()
        {
            if (fd >= 0) {
                close(fd);
                fd = -1;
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
        const int fd = open(filePath.GetStr().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        auto handle    = std::make_unique<PlatformHandle>();
        handle->fd     = fd;
        platformHandle = std::move(handle);
        return true;
    }

    bool NativeFile::QueryHandleSize(uint64_t &outSize) const
    {
        struct stat st {};
        if (fstat(platformHandle->fd, &st) != 0 || st.st_size < 0) {
            return false;
        }
        outSize = static_cast<uint64_t>(st.st_size);
        return true;
    }

    FileReadResult NativeFile::ReadRangeFromHandle(uint64_t offset, uint64_t size, uint8_t *out) const
    {
        uint64_t totalRead = 0;
        while (totalRead < size) {
            const size_t  chunk = static_cast<size_t>(std::min<uint64_t>(size - totalRead, static_cast<uint64_t>(std::numeric_limits<ssize_t>::max())));
            const ssize_t n     = pread(platformHandle->fd, out + totalRead, chunk, static_cast<off_t>(offset + totalRead));
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return {FileReadError::IOError, totalRead};
            }
            if (n == 0) {
                return {FileReadError::ShortRead, totalRead};
            }
            totalRead += static_cast<uint64_t>(n);
        }
        return {FileReadError::None, totalRead};
    }

} // namespace sky
