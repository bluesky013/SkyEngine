//
// Created by blues on 2024/4/1.
//

#pragma once

#include <core/archive/BinaryData.h>
#include <core/archive/StreamArchive.h>
#include <core/file/FileTransaction.h>
#include <core/template/ReferenceObject.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace sky {

    enum class FileReadError : uint32_t {
        None = 0,
        NotFound,
        OutOfRange,
        ShortRead,
        Corrupt,
        IOError,
        END,
    };

    struct FileReadResult {
        FileReadError error     = FileReadError::None;
        uint64_t      bytesRead = 0;

        explicit operator bool() const
        {
            return error == FileReadError::None;
        }
    };

    // Canonicalizes logical asset/package paths using '/' separators; rejects '..' traversal,
    // leading separators, drive colons, and embedded NUL bytes.
    bool NormalizeLogicalPath(std::string_view raw, std::string &out, bool allowEmpty = false);

    class IFile;
    class IFileSystem;

    using FilePtr       = CounterPtr<IFile>;
    using FileSystemPtr = CounterPtr<IFileSystem>;

    class NativeFileSystem;
    using NativeFileSystemPtr = CounterPtr<NativeFileSystem>;

    // maybe support for wstring
    class FilePath {
    public:
        FilePath();
        FilePath(const char *filePath_);                  // NOLINT
        FilePath(const std::string &filePath_);           // NOLINT
        FilePath(const std::filesystem::path &filePath_); // NOLINT
        ~FilePath() = default;

        FilePath &operator/=(const FilePath &sub);
        FilePath  operator/(const FilePath &sub) const;

        FilePath Relative(const FilePath &base) const;

        std::string GetStr() const;
        void        MakeDirectory() const;
        bool        Exist() const;
        FilePath    Parent() const;
        FilePath    FullPath() const;
        std::string FileName() const;
        std::string FileNameWithoutExt() const;
        std::string Extension() const;
        void        ReplaceExtension(const std::string &name);

        std::fstream  OpenFStream(std::ios_base::openmode) const;
        std::ifstream OpenIFStream(std::ios_base::openmode) const;

        bool operator==(const FilePath &rhs) const
        {
            return filePath == rhs.filePath;
        }
        size_t HashValue() const noexcept
        {
            return std::filesystem::hash_value(filePath);
        }

    private:
        friend class NativeFileSystem;

        std::filesystem::path filePath;
    };

    struct FileScanError {
        FilePath        path;
        std::error_code code;
    };

    // A failed scan never exposes a partial file list.
    using FileScanResult = std::variant<std::vector<FilePath>, FileScanError>;

    class IFile : public RefObject {
    public:
        explicit IFile()  = default;
        ~IFile() override = default;

        virtual bool GetSize(uint64_t &outSize) const
        {
            (void)outSize;
            return false;
        }

        // Thread-safe positional range read for read-only consumers.
        virtual FileReadResult ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const
        {
            (void)offset;
            (void)size;
            (void)out;
            return {FileReadError::IOError, 0};
        }

        virtual void ReadData(uint64_t offset, uint64_t size, uint8_t *out)
        {
            (void)ReadRange(offset, size, out);
        }

        virtual IStreamArchivePtr ReadAsArchive()  = 0;
        virtual OStreamArchivePtr WriteAsArchive() = 0;

        virtual bool          ReadBin(std::vector<uint8_t> &out) = 0;
        virtual bool          ReadString(std::string &out)       = 0;
        virtual BinaryDataPtr ReadBin()                          = 0;

        virtual uint64_t    AppendData(const char *data, uint64_t size) = 0;
        virtual std::string GetPath() const                             = 0;
    };

    class NativeFile : public IFile {
    public:
        explicit NativeFile(const FilePath &path);
        ~NativeFile() override;

        bool           GetSize(uint64_t &outSize) const override;
        FileReadResult ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const override;
        void           ReadData(uint64_t offset, uint64_t size, uint8_t *out) override;
        bool           ReadBin(std::vector<uint8_t> &out) override;
        BinaryDataPtr  ReadBin() override;
        bool           ReadString(std::string &out) override;

        uint64_t AppendData(const char *data, uint64_t size) override;

        IStreamArchivePtr ReadAsArchive() override;
        OStreamArchivePtr WriteAsArchive() override;

        std::string GetPath() const override;

    private:
        struct PlatformHandle;

        bool           EnsureReadHandle() const;
        bool           QueryHandleSize(uint64_t &outSize) const;
        FileReadResult ReadRangeFromHandle(uint64_t offset, uint64_t size, uint8_t *out) const;

        FilePath                                filePath;
        mutable std::mutex                      handleMutex;
        mutable std::unique_ptr<PlatformHandle> platformHandle;
    };

    class IFileSystem : public RefObject {
    public:
        IFileSystem()           = default;
        ~IFileSystem() override = default;

        virtual void Copy(const FilePath &from, const FilePath &to) const
        {
        }
        // Legacy rename entry point. Transactional callers use ReplaceFileAtomic's explicit status.
        virtual bool Rename(const FilePath &from, const FilePath &to) const
        {
            return false;
        }
        virtual FileOperationStatus WriteFileExclusive(const FilePath &, std::span<const uint8_t>) const
        {
            return {FileOperationError::Unsupported, "durable exclusive writes are unavailable"};
        }
        virtual FileOperationStatus ReplaceFileAtomic(const FilePath &, const FilePath &) const
        {
            return {FileOperationError::Unsupported, "atomic replacement is unavailable"};
        }
        // Caller owns closed staging and a stable, symlink-free directory tree.
        // Never replaces final; failed cleanup may leave both names. Directory durability is confirmed separately.
        virtual FileOperationStatus InstallFileNoReplace(const FilePath &, const FilePath &) const
        {
            return {FileOperationError::Unsupported, "exclusive file installation is unavailable"};
        }
        // Confirms OS flush of an existing regular file in the same stable, symlink-free owned tree.
        virtual FileOperationStatus FlushFile(const FilePath &) const
        {
            return {FileOperationError::Unsupported, "existing file flush is unavailable"};
        }
        // Requires the same stable directory ownership; confirms only this directory's OS flush.
        // Newly created ancestors require separate confirmation.
        virtual FileOperationStatus FlushDirectory(const FilePath &) const
        {
            return {FileOperationError::Unsupported, "directory flush is unavailable"};
        }
        virtual FileOperationStatus AcquireFileLock(const FilePath &, FileLockPtr &) const
        {
            return {FileOperationError::Unsupported, "exclusive file locks are unavailable"};
        }
        virtual FileOperationStatus RemoveFile(const FilePath &) const
        {
            return {FileOperationError::Unsupported, "file removal is unavailable"};
        }
        virtual bool FileExist(const FilePath &path) const = 0;
        virtual void MakeDir(const FilePath &path)
        {
        }
        virtual FilePtr OpenFile(const FilePath &name)         = 0;
        virtual FilePtr CreateOrOpenFile(const FilePath &name) = 0;
        virtual bool    IsReadOnly() const
        {
            return true;
        }
        virtual FileSystemPtr CreateSubSystem(const std::string &path, bool createDir)
        {
            return nullptr;
        }
        virtual const FilePath &GetPath() const
        {
            static FilePath path;
            return path;
        }
    };

    class NativeFileSystem : public IFileSystem {
    public:
        explicit NativeFileSystem(const FilePath &root);
        ~NativeFileSystem() override = default;

        bool FileExist(const FilePath &path) const override;
        void MakeDir(const FilePath &path) override;

        FilePtr OpenFile(const FilePath &path) override;
        FilePtr CreateOrOpenFile(const FilePath &path) override;

        bool IsReadOnly() const override
        {
            return false;
        }
        const FilePath &GetPath() const override
        {
            return fsRoot;
        }

        void                Copy(const FilePath &from, const FilePath &to) const override;
        bool                Rename(const FilePath &from, const FilePath &to) const override;
        FileOperationStatus WriteFileExclusive(const FilePath &path, std::span<const uint8_t> bytes) const override;
        FileOperationStatus ReplaceFileAtomic(const FilePath &from, const FilePath &to) const override;
        FileOperationStatus InstallFileNoReplace(const FilePath &from, const FilePath &to) const override;
        FileOperationStatus FlushFile(const FilePath &path) const override;
        FileOperationStatus FlushDirectory(const FilePath &path) const override;
        FileOperationStatus AcquireFileLock(const FilePath &path, FileLockPtr &out) const override;
        FileOperationStatus RemoveFile(const FilePath &path) const override;
        bool                IsSubDir(const std::string &path) const;
        FileSystemPtr       CreateSubSystem(const std::string &path, bool createDir) override;

        [[nodiscard]] static FileScanResult FilterFiles(const FilePath &path, const std::string &ext);
        // Single-pass variant: walks the tree once and keeps files matching any of `extensions`.
        [[nodiscard]] static FileScanResult FilterFiles(const FilePath &path, const std::vector<std::string> &extensions);

    private:
        FilePath fsRoot;
    };

    struct PackageVolumeSpec {
        std::string path;
        uint64_t    expectedSize = 0;
    };

    struct PackageGroupSpec {
        std::string                    name;
        uint64_t                       expectedPackageId = 0;
        bool                           checkPackageId    = false;
        std::vector<PackageVolumeSpec> volumes;
    };

    // Read-only filesystem backed by one or more `.pkg` volumes; source owns volume I/O.
    class PackageFileSystem : public IFileSystem {
    public:
        static constexpr uint32_t FORMAT_VERSION = 1;
        static constexpr uint32_t MAX_VOLUMES    = 999;

        PackageFileSystem(const FileSystemPtr &source, std::string volumePath);
        ~PackageFileSystem() override;

        // Opens and validates all groups/volumes into one O(1) lookup index; returns nullptr on error.
        static CounterPtr<PackageFileSystem> Create(const FileSystemPtr &source, const std::vector<PackageGroupSpec> &groups);

        bool            FileExist(const FilePath &path) const override;
        FilePtr         OpenFile(const FilePath &path) override;
        FilePtr         CreateOrOpenFile(const FilePath &path) override;
        bool            IsReadOnly() const override { return true; }
        FileSystemPtr   CreateSubSystem(const std::string &path, bool createDir) override;
        const FilePath &GetPath() const override { return selfPath; }

        bool     IsValid() const;
        uint64_t PackageId() const;
        uint32_t VolumeIndex() const;
        uint32_t VolumeCount() const;
        uint64_t VolumeSize() const;

    private:
        struct Entry;
        struct VolumeData;

        explicit PackageFileSystem(std::shared_ptr<const VolumeData> volumeData, std::string prefix = {});

        static std::shared_ptr<VolumeData> LoadSingleVolume(const FileSystemPtr &source, const std::string &volumePath);
        static std::shared_ptr<VolumeData> LoadGroups(const FileSystemPtr &source, const std::vector<PackageGroupSpec> &groups,
                                                      bool validateSequence);
        void                               BuildSelfPath();
        bool                               Resolve(const FilePath &path, std::string &out) const;
        const Entry                       *Find(const std::string &name) const;

        std::shared_ptr<const VolumeData> volume;
        std::string                       prefix;
        FilePath                          selfPath;
    };
} // namespace sky

namespace std {

    template <>
    struct hash<sky::FilePath> {
        size_t operator()(const sky::FilePath &path) const noexcept
        {
            return path.HashValue();
        }
    };

} // namespace std
