//
// Created by blues on 2024/4/1.
//

#include <core/file/FileSystem.h>

#include <algorithm>
#include <cerrno>
#include <core/archive/FileArchive.h>
#include <core/archive/MemoryStreamArchive.h>
#include <core/file/FileIO.h>
#include <core/util/String.h>
#include <filesystem>
#include <limits>
#if defined(_WIN32)
    #include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
    #include <fcntl.h>
    #include <sys/stat.h>
    #include <unistd.h>
#endif

namespace sky {

    bool NormalizeLogicalPath(std::string_view raw, std::string &out, bool allowEmpty)
    {
        out.clear();
        if (raw.find('\0') != std::string_view::npos || raw.find(':') != std::string_view::npos) {
            return false;
        }
        if (!raw.empty() && (raw.front() == '/' || raw.front() == '\\')) {
            return false;
        }
        std::string normalized;
        normalized.reserve(raw.size());
        size_t offset = 0;
        while (offset < raw.size()) {
            const size_t           end     = raw.find_first_of("/\\", offset);
            const std::string_view segment = raw.substr(offset, (end == std::string_view::npos ? raw.size() : end) - offset);
            if (segment == "..") {
                return false;
            }
            if (!segment.empty() && segment != ".") {
                if (!normalized.empty()) {
                    normalized.push_back('/');
                }
                normalized.append(segment);
            }
            if (end == std::string_view::npos) {
                break;
            }
            offset = end + 1;
        }
        if (normalized.empty() && !allowEmpty) {
            return false;
        }
        out = std::move(normalized);
        return true;
    }

    FilePath::FilePath() : FilePath("")
    {
    }

    FilePath::FilePath(const char *filePath_) : FilePath(std::string(filePath_))
    {
    }

    FilePath::FilePath(const std::filesystem::path &filePath_) : filePath(filePath_) // NOLINT
    {
        filePath.make_preferred();
    }

    FilePath::FilePath(const std::string &filePath_) : filePath(filePath_) // NOLINT
    {
        filePath.make_preferred();
    }

    void FilePath::MakeDirectory() const
    {
        std::error_code error;
        if (!std::filesystem::exists(filePath, error) && !error) {
            std::filesystem::create_directories(filePath, error);
        }
    }

    bool FilePath::Exist() const
    {
        std::error_code error;
        return std::filesystem::exists(filePath, error) && !error;
    }

    FilePath FilePath::Parent() const
    {
        return FilePath{filePath.parent_path()};
    }

    FilePath FilePath::FullPath() const
    {
        std::error_code error;
        const auto      abs = std::filesystem::absolute(filePath, error);
        return error ? FilePath(filePath) : FilePath(abs);
    }

    std::string FilePath::FileName() const
    {
        return filePath.filename().string();
    }

    std::string FilePath::FileNameWithoutExt() const
    {
        return filePath.stem().string();
    }

    std::string FilePath::Extension() const
    {
        return filePath.extension().string();
    }

    void FilePath::ReplaceExtension(const std::string &name)
    {
        filePath.replace_extension(name);
    }

    std::fstream FilePath::OpenFStream(std::ios_base::openmode mode) const
    {
        return std::fstream(filePath, mode);
    }

    std::ifstream FilePath::OpenIFStream(std::ios_base::openmode mode) const
    {
        return std::ifstream(filePath, mode);
    }

    FilePath FilePath::Relative(const FilePath &base) const
    {
        std::error_code error;
        const auto      result = std::filesystem::relative(filePath, base.filePath, error);
        return error ? FilePath(filePath.lexically_relative(base.filePath)) : FilePath(result);
    }

    FilePath &FilePath::operator/=(const FilePath &sub)
    {
        filePath /= sub.filePath;
        return *this;
    }

    FilePath FilePath::operator/(const FilePath &sub) const
    {
        return FilePath(filePath) /= sub;
    }

    std::string FilePath::GetStr() const
    {
        return filePath.string();
    }

    IStreamArchivePtr NativeFile::ReadAsArchive()
    {
        return new IFileArchive(filePath);
    }

    OStreamArchivePtr NativeFile::WriteAsArchive()
    {
        return new OFileArchive(filePath);
    }

    std::string NativeFile::GetPath() const
    {
        return filePath.GetStr();
    }

    bool NativeFile::ReadBin(std::vector<uint8_t> &out)
    {
        return sky::ReadBin(filePath, out);
    }

    BinaryDataPtr NativeFile::ReadBin()
    {
        return sky::ReadBin(filePath);
    }

    bool NativeFile::ReadString(std::string &out)
    {
        return sky::ReadString(filePath, out);
    }

    NativeFile::NativeFile(const FilePath &path) : filePath(path)
    {
    }

    NativeFile::~NativeFile()
    {
#if defined(_WIN32)
        if (readHandle != nullptr) {
            CloseHandle(static_cast<HANDLE>(readHandle));
            readHandle = nullptr;
        }
#else
        if (readFd >= 0) {
            close(readFd);
            readFd = -1;
        }
#endif
    }

    bool NativeFile::EnsureReadHandle() const
    {
        std::lock_guard<std::mutex> lock(handleMutex);
#if defined(_WIN32)
        if (readHandle != nullptr) {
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
        readHandle = handle;
        return true;
#elif defined(__unix__) || defined(__APPLE__)
        if (readFd >= 0) {
            return true;
        }
        const int fd = open(filePath.GetStr().c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            return false;
        }
        readFd = fd;
        return true;
#else
        return false;
#endif
    }

    bool NativeFile::GetSize(uint64_t &outSize) const
    {
        if (EnsureReadHandle()) {
#if defined(_WIN32)
            LARGE_INTEGER size{};
            if (!GetFileSizeEx(static_cast<HANDLE>(readHandle), &size) || size.QuadPart < 0) {
                return false;
            }
            outSize = static_cast<uint64_t>(size.QuadPart);
            return true;
#elif defined(__unix__) || defined(__APPLE__)
            struct stat st {};
            if (fstat(readFd, &st) != 0 || st.st_size < 0) {
                return false;
            }
            outSize = static_cast<uint64_t>(st.st_size);
            return true;
#endif
        }
        std::error_code error;
        const auto      sz = std::filesystem::file_size(std::filesystem::path(filePath.GetStr()), error);
        if (error) {
            return false;
        }
        outSize = static_cast<uint64_t>(sz);
        return true;
    }

    FileReadResult NativeFile::ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const
    {
        if (size == 0) {
            uint64_t fileSize = 0;
            if (!GetSize(fileSize)) {
                return {FileReadError::NotFound, 0};
            }
            return offset <= fileSize ? FileReadResult{FileReadError::None, 0} : FileReadResult{FileReadError::OutOfRange, 0};
        }
        if (out == nullptr) {
            return {FileReadError::IOError, 0};
        }
        if (!EnsureReadHandle()) {
            return {FileReadError::NotFound, 0};
        }
        uint64_t fileSize = 0;
        if (!GetSize(fileSize)) {
            return {FileReadError::IOError, 0};
        }
        if (offset > fileSize || size > fileSize - offset) {
            return {FileReadError::OutOfRange, 0};
        }
#if defined(_WIN32)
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
            const DWORD    chunk     = static_cast<DWORD>(std::min<uint64_t>(size - totalRead, 64ULL * 1024ULL * 1024ULL));
            ResetEvent(eventHandle);
            OVERLAPPED ov{};
            ov.Offset     = static_cast<DWORD>(curOffset & 0xFFFFFFFFULL);
            ov.OffsetHigh = static_cast<DWORD>((curOffset >> 32) & 0xFFFFFFFFULL);
            ov.hEvent     = eventHandle;
            DWORD bytes   = 0;
            if (!ReadFile(static_cast<HANDLE>(readHandle), out + totalRead, chunk, &bytes, &ov)) {
                const DWORD err = GetLastError();
                if (err == ERROR_IO_PENDING) {
                    if (!GetOverlappedResult(static_cast<HANDLE>(readHandle), &ov, &bytes, TRUE)) {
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
#elif defined(__unix__) || defined(__APPLE__)
        uint64_t totalRead = 0;
        while (totalRead < size) {
            const size_t  chunk = static_cast<size_t>(std::min<uint64_t>(size - totalRead, static_cast<uint64_t>(std::numeric_limits<ssize_t>::max())));
            const ssize_t n     = pread(readFd, out + totalRead, chunk, static_cast<off_t>(offset + totalRead));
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
#else
        return {FileReadError::IOError, 0};
#endif
    }

    void NativeFile::ReadData(uint64_t offset, uint64_t size, uint8_t *out)
    {
        (void)ReadRange(offset, size, out);
    }

    uint64_t NativeFile::AppendData(const char *data, uint64_t size)
    {
        std::fstream file = filePath.OpenFStream(std::ios::out | std::ios::binary | std::ios::app);
        file.write(reinterpret_cast<const char *>(data), size);
        auto offset = file.tellp();
        return static_cast<uint64_t>(offset) - size;
    }

    NativeFileSystem::NativeFileSystem(const FilePath &root) : fsRoot(root.FullPath())
    {
        fsRoot.MakeDirectory();
    }

    bool NativeFileSystem::FileExist(const FilePath &path) const
    {
        FilePath res = fsRoot;
        res /= path;
        return res.Exist();
    }

    void NativeFileSystem::MakeDir(const FilePath &path)
    {
        FilePath res = fsRoot;
        res /= path;

        res.MakeDirectory();
    }

    bool NativeFileSystem::Rename(const FilePath &from, const FilePath &to) const
    {
        return static_cast<bool>(ReplaceFileAtomic(from, to));
    }

    FilePtr NativeFileSystem::OpenFile(const FilePath &path)
    {
        FilePath res = fsRoot;
        res /= path;

        return res.Exist() ? new NativeFile(res) : nullptr;
    }

    FilePtr NativeFileSystem::CreateOrOpenFile(const FilePath &path)
    {
        FilePath res = fsRoot;
        res /= path;

        return new NativeFile(res);
    }

    void NativeFileSystem::Copy(const FilePath &from, const FilePath &to) const
    {
        auto            fromPath = from.filePath.is_absolute() ? from.filePath : (fsRoot / from).filePath;
        auto            toPath   = to.filePath.is_absolute() ? to.filePath : (fsRoot / to).filePath;
        std::error_code error;
        std::filesystem::copy(fromPath, toPath, std::filesystem::copy_options::overwrite_existing, error);
    }

    bool NativeFileSystem::IsSubDir(const std::string &path) const
    {
        return path.find(fsRoot.GetStr()) != std::string::npos;
    }

    FileSystemPtr NativeFileSystem::CreateSubSystem(const std::string &path, bool createDir)
    {
        auto subDir = FilePath(fsRoot.GetStr() + "/" + path);
        if (createDir) {
            subDir.MakeDirectory();
        }
        return new NativeFileSystem(subDir);
    }

    FileScanResult NativeFileSystem::FilterFiles(const FilePath &path, const std::string &ext)
    {
        return FilterFiles(path, std::vector<std::string>{ext});
    }

    FileScanResult NativeFileSystem::FilterFiles(const FilePath &path, const std::vector<std::string> &extensions)
    {
        std::vector<FilePath> result;
        if (extensions.empty()) {
            return result;
        }

        std::error_code                               error;
        std::filesystem::recursive_directory_iterator iter(path.filePath, error), end;
        if (error) {
            return FileScanError{path, error};
        }
        while (iter != end) {
            const auto entryPath = iter->path();
            const bool regular   = iter->is_regular_file(error);
            if (error) {
                return FileScanError{FilePath(entryPath), error};
            }
            if (regular) {
                const auto ext = entryPath.extension().string();
                if (std::find(extensions.begin(), extensions.end(), ext) != extensions.end()) {
                    // Source identity follows the scanned name, including file symlink aliases.
                    const auto relative = entryPath.lexically_relative(path.filePath);
                    result.emplace_back(relative);
                }
            }
            iter.increment(error);
            if (error) {
                return FileScanError{FilePath(entryPath), error};
            }
        }
        return result;
    }
} // namespace sky
