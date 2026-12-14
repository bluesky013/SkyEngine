#include "OHOSBundleFileSystem.h"

#include <algorithm>
#include <cerrno>
#include <core/archive/MemoryStreamArchive.h>
#include <core/logger/Logger.h>
#include <limits>
#include <mutex>
#include <rawfile/raw_file.h>
#include <rawfile/raw_file_manager.h>
#include <string_view>
#include <unistd.h>

namespace sky {

    namespace {
        constexpr const char *TAG = "OHOSRawfile";

        bool NormalizePath(std::string_view path, std::string &out)
        {
            out.clear();
            if ((!path.empty() && (path.front() == '/' || path.front() == '\\')) || path.find('\0') != std::string_view::npos ||
                path.find(':') != std::string_view::npos) {
                return false;
            }
            size_t offset = 0;
            while (offset < path.size()) {
                const size_t end     = path.find_first_of("/\\", offset);
                const auto   segment = path.substr(offset, (end == std::string_view::npos ? path.size() : end) - offset);
                if (segment == "..") {
                    out.clear();
                    return false;
                }
                if (!segment.empty() && segment != ".") {
                    if (!out.empty()) {
                        out += '/';
                    }
                    out.append(segment);
                }
                if (end == std::string_view::npos) {
                    break;
                }
                offset = end + 1;
            }
            return true;
        }

        struct RawFileCloser {
            void operator()(RawFile64 *file) const
            {
                OH_ResourceManager_CloseRawFile64(file);
            }
        };
        using RawFileHandle = std::unique_ptr<RawFile64, RawFileCloser>;

        bool ReadExact(RawFile64 *file, uint8_t *data, size_t size)
        {
            if (size != 0 && data == nullptr) {
                return false;
            }
            size_t offset = 0;
            while (offset < size) {
                const auto    chunk = static_cast<int64_t>(std::min(size - offset, size_t{1024 * 1024}));
                const int64_t count = OH_ResourceManager_ReadRawFile64(file, data + offset, chunk);
                if (count <= 0 || count > chunk) {
                    return false;
                }
                offset += static_cast<size_t>(count);
            }
            return true;
        }

        class Rawfile final : public IFile {
        public:
            Rawfile(std::shared_ptr<NativeResourceManager> resources, std::string name) : manager(std::move(resources)), path(std::move(name))
            {
            }

            ~Rawfile() override
            {
                if (hasRawDesc) {
                    OH_ResourceManager_ReleaseRawFileDescriptor64(&rawDesc);
                    hasRawDesc = false;
                }
            }

            bool GetSize(uint64_t &outSize) const override
            {
                if (EnsureRawFd()) {
                    outSize = rawLength;
                    return true;
                }
                auto          file   = Open();
                const int64_t length = file ? OH_ResourceManager_GetRawFileSize64(file.get()) : -1;
                if (length < 0) {
                    return false;
                }
                outSize = static_cast<uint64_t>(length);
                return true;
            }

            FileReadResult ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const override
            {
                if (size != 0 && out == nullptr) {
                    return {FileReadError::IOError, 0};
                }
                if (EnsureRawFd()) {
                    if (offset > rawLength || size > rawLength - offset) {
                        return {FileReadError::OutOfRange, 0};
                    }
                    uint64_t totalRead = 0;
                    while (totalRead < size) {
                        const uint64_t relOffset = offset + totalRead;
                        if (rawStart > static_cast<uint64_t>(std::numeric_limits<off64_t>::max()) - relOffset) {
                            return {FileReadError::OutOfRange, totalRead};
                        }
                        const size_t  chunk = static_cast<size_t>(std::min<uint64_t>(size - totalRead, static_cast<uint64_t>(std::numeric_limits<ssize_t>::max())));
                        const ssize_t n     = pread64(rawDesc.fd, out + totalRead, chunk, static_cast<off64_t>(rawStart + relOffset));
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
                auto          file   = Open();
                const int64_t length = file ? OH_ResourceManager_GetRawFileSize64(file.get()) : -1;
                if (!file) {
                    return {FileReadError::NotFound, 0};
                }
                if (length < 0 || offset > static_cast<uint64_t>(length) || size > static_cast<uint64_t>(length) - offset) {
                    return {FileReadError::OutOfRange, 0};
                }
                if (size == 0) {
                    return {FileReadError::None, 0};
                }
                if (size > std::numeric_limits<size_t>::max() ||
                    OH_ResourceManager_SeekRawFile64(file.get(), static_cast<int64_t>(offset), SEEK_SET) != 0) {
                    return {FileReadError::IOError, 0};
                }
                if (!ReadExact(file.get(), out, static_cast<size_t>(size))) {
                    return {FileReadError::ShortRead, 0};
                }
                return {FileReadError::None, size};
            }

            void ReadData(uint64_t offset, uint64_t size, uint8_t *out) override
            {
                if (!ReadRange(offset, size, out)) {
                    LOG_E(TAG, "Cannot read rawfile range '%s'", path.c_str());
                }
            }

            bool ReadBin(std::vector<uint8_t> &out) override
            {
                out.clear();
                uint64_t length = 0;
                if (!GetSize(length) || length > out.max_size()) {
                    return false;
                }
                out.resize(static_cast<size_t>(length));
                if (!ReadRange(0, length, out.data())) {
                    out.clear();
                    return false;
                }
                return true;
            }

            BinaryDataPtr ReadBin() override
            {
                uint64_t length = 0;
                if (!GetSize(length) || length > std::numeric_limits<uint32_t>::max()) {
                    return {};
                }
                BinaryDataPtr data = new BinaryData(static_cast<uint32_t>(length));
                return ReadRange(0, length, data->Data()) ? data : BinaryDataPtr{};
            }

            bool ReadString(std::string &out) override
            {
                out.clear();
                uint64_t length = 0;
                if (!GetSize(length) || length > out.max_size()) {
                    return false;
                }
                out.resize(static_cast<size_t>(length));
                if (!ReadRange(0, length, reinterpret_cast<uint8_t *>(out.data()))) {
                    out.clear();
                    return false;
                }
                return true;
            }

            IStreamArchivePtr ReadAsArchive() override
            {
                const BinaryDataPtr data = ReadBin();
                return data != nullptr ? IStreamArchivePtr(new IMemoryArchive(data)) : IStreamArchivePtr{};
            }
            OStreamArchivePtr WriteAsArchive() override
            {
                return {};
            }
            uint64_t AppendData(const char *, uint64_t) override
            {
                return 0;
            }
            std::string GetPath() const override
            {
                return path;
            }

        private:
            bool EnsureRawFd() const
            {
                std::lock_guard<std::mutex> lock(fdMutex);
                if (fdProbed) {
                    return hasRawDesc;
                }
                fdProbed  = true;
                auto file = Open();
                if (!file) {
                    return false;
                }
                RawFileDescriptor64 desc{};
                if (OH_ResourceManager_GetRawFileDescriptor64(file.get(), &desc)) {
                    if (desc.fd >= 0 && desc.start >= 0 && desc.length >= 0) {
                        rawDesc    = desc;
                        rawStart   = static_cast<uint64_t>(desc.start);
                        rawLength  = static_cast<uint64_t>(desc.length);
                        hasRawDesc = true;
                        return true;
                    }
                    OH_ResourceManager_ReleaseRawFileDescriptor64(&desc);
                }
                return false;
            }

            RawFileHandle Open() const
            {
                return RawFileHandle(OH_ResourceManager_OpenRawFile64(manager.get(), path.c_str()));
            }

            std::shared_ptr<NativeResourceManager> manager;
            std::string                            path;
            mutable std::mutex                     fdMutex;
            mutable bool                           fdProbed   = false;
            mutable bool                           hasRawDesc = false;
            mutable RawFileDescriptor64            rawDesc{};
            mutable uint64_t                       rawStart  = 0;
            mutable uint64_t                       rawLength = 0;
        };

        class RawfileSystem final : public IFileSystem {
        public:
            RawfileSystem(std::shared_ptr<NativeResourceManager> resources, std::string root)
                : manager(std::move(resources)), base(std::move(root)), selfPath("ohos|" + base)
            {
            }

            bool FileExist(const FilePath &path) const override
            {
                std::string name;
                return Resolve(path.GetStr(), name) && RawFileHandle(OH_ResourceManager_OpenRawFile64(manager.get(), name.c_str())) != nullptr;
            }
            FilePtr OpenFile(const FilePath &path) override
            {
                std::string name;
                if (!Resolve(path.GetStr(), name) || !RawFileHandle(OH_ResourceManager_OpenRawFile64(manager.get(), name.c_str()))) {
                    return {};
                }
                return new Rawfile(manager, std::move(name));
            }
            FilePtr CreateOrOpenFile(const FilePath &) override
            {
                return {};
            }
            FileSystemPtr CreateSubSystem(const std::string &path, bool createDir) override
            {
                std::string name;
                if (createDir || !NormalizePath(path, name)) {
                    return {};
                }
                name = base + name;
                if (!name.empty() && name.back() != '/') {
                    name += '/';
                }
                return new RawfileSystem(manager, std::move(name));
            }
            const FilePath &GetPath() const override
            {
                return selfPath;
            }

        private:
            bool Resolve(const std::string &path, std::string &out) const
            {
                if (!NormalizePath(path, out) || out.empty()) {
                    return false;
                }
                out = base + out;
                return true;
            }
            std::shared_ptr<NativeResourceManager> manager;
            std::string                            base;
            FilePath                               selfPath;
        };
    } // namespace

    FileSystemPtr CreateOHOSBundleFileSystem(std::shared_ptr<NativeResourceManager> manager)
    {
        return manager ? FileSystemPtr(new RawfileSystem(std::move(manager), {})) : FileSystemPtr{};
    }

} // namespace sky
