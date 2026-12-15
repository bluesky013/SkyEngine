//
// Created by blues on 2024/5/16.
//

#pragma once

#include <core/file/FileSystem.h>
#include <mutex>

namespace sky {

    class AndroidAssetFile : public IFile {
    public:
        explicit AndroidAssetFile(const FilePath &name);
        ~AndroidAssetFile() override;

        bool           GetSize(uint64_t &outSize) const override;
        FileReadResult ReadRange(uint64_t offset, uint64_t size, uint8_t *out) const override;
        void           ReadData(uint64_t offset, uint64_t size, uint8_t *out) override;

        IStreamArchivePtr ReadAsArchive() override;
        OStreamArchivePtr WriteAsArchive() override;

        bool          ReadBin(std::vector<uint8_t> &out) override;
        BinaryDataPtr ReadBin() override;
        bool          ReadString(std::string &out) override;

        uint64_t AppendData(const char *data, uint64_t size) override
        {
            return 0;
        }
        std::string GetPath() const override
        {
            return path;
        }

    private:
        bool EnsureRawFd() const;

        std::string        path;
        bool               valid = false;
        mutable std::mutex fdMutex;
        mutable bool       fdProbed    = false;
        mutable int        rawFd       = -1;
        mutable uint64_t   rawStart    = 0;
        mutable uint64_t   rawLength   = 0;
    };

    class AndroidBundleFileSystem : public IFileSystem {
    public:
        explicit AndroidBundleFileSystem(const std::string &basePath);
        ~AndroidBundleFileSystem() override = default;

        bool FileExist(const FilePath &path) const override;
        //        IArchivePtr ReadAsArchive(const std::string &path) override;
        //        OArchivePtr WriteAsArchive(const std::string &path) override;
        FilePtr       OpenFile(const FilePath &name) override;
        FilePtr       CreateOrOpenFile(const FilePath &name) override;
        FileSystemPtr CreateSubSystem(const std::string &path, bool createDir) override;
        const FilePath &GetPath() const override { return selfPath; }

    private:
        std::string basePath;
        FilePath    selfPath{"apk"};
        bool        valid = false;
    };

} // namespace sky
