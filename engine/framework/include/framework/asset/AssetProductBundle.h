//
// Created by blues on 2024/6/26.
//

#pragma once

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>
#include <framework/asset/AssetCommon.h>
#include <framework/asset/AssetProduct.h>

namespace sky {

    // Single concrete product bundle backed by either a writable directory or read-only .pkg filesystem.
    class AssetProductBundle {
    public:
        explicit AssetProductBundle(const FileSystemPtr &fs_, const ProductBundleKey &key_) // NOLINT
            : fs(fs_), key(key_)
        {
        }
        ~AssetProductBundle() = default;

        FilePtr OpenFile(const Uuid &uuid) const;
        bool    IsReadOnly() const
        {
            return !fs || fs->IsReadOnly();
        }

        const ProductBundleKey &GetKey() const
        {
            return key;
        }
        const FileSystemPtr &GetFileSystem() const
        {
            return fs;
        }

    private:
        FileSystemPtr    fs;
        ProductBundleKey key;
    };

    // Compatibility aliases during Stage 1 transition; new call sites construct AssetProductBundle directly.
    using HashedAssetBundle  = AssetProductBundle;
    using PackageAssetBundle = AssetProductBundle;

} // namespace sky
