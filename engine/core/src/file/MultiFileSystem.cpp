//
// Created on 2026/09/12.
//

#include <core/file/MultiFileSystem.h>

#include <utility>

namespace sky {

    void MultiFileSystem::AddFileSystem(FileSystemPtr fs)
    {
        if (fs == nullptr) {
            return;
        }
        mFileSystems.emplace_back(std::move(fs));
        RefreshPath();
    }

    void MultiFileSystem::RefreshPath()
    {
        std::string identity = "multi";
        for (const auto &fs : mFileSystems) {
            if (fs != nullptr) {
                identity += "|";
                identity += fs->GetPath().GetStr();
            }
        }
        compositePath = FilePath(identity);
    }

    bool MultiFileSystem::FileExist(const FilePath &path) const
    {
        for (const auto &fs : mFileSystems) {
            if (fs->FileExist(path)) {
                return true;
            }
        }
        return false;
    }

    FilePtr MultiFileSystem::OpenFile(const FilePath &path)
    {
        for (const auto &fs : mFileSystems) {
            const auto file = fs->OpenFile(path);
            if (file != nullptr) {
                return file;
            }
        }
        return nullptr;
    }

    FilePtr MultiFileSystem::CreateOrOpenFile(const FilePath &path)
    {
        for (const auto &fs : mFileSystems) {
            if (!fs->IsReadOnly()) {
                return fs->CreateOrOpenFile(path);
            }
        }
        return nullptr;
    }

    bool MultiFileSystem::IsReadOnly() const
    {
        for (const auto &fs : mFileSystems) {
            if (!fs->IsReadOnly()) {
                return false;
            }
        }
        return true;
    }

    FileSystemPtr MultiFileSystem::CreateSubSystem(const std::string &path, bool createDir)
    {
        CounterPtr<MultiFileSystem> multi = new MultiFileSystem();
        bool                        any   = false;
        for (const auto &fs : mFileSystems) {
            auto sub = fs->CreateSubSystem(path, createDir);
            if (sub != nullptr) {
                multi->AddFileSystem(std::move(sub));
                any = true;
            }
        }
        if (!any) {
            return nullptr;
        }
        return multi;
    }

} // namespace sky
