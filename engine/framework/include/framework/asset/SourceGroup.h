//
// Created on 2026/12/01.
//

#pragma once

#include <framework/asset/AssetProduct.h>

namespace sky {
    inline constexpr const char *SOURCE_GROUP_PENDING = ".source-group.pending";
    struct SourceGroupFile {
        std::string          name;
        std::vector<uint8_t> bytes;
    };
    // Offline, one directory. Pending groups block cook until explicit recovery; products are not changed.
    ProductStatus PublishSourceGroup(const FileSystemPtr &,
                                     std::span<const SourceGroupFile>,
                                     std::string_view expectedManifest,
                                     std::string_view expectedRevision = {});
    ProductStatus RecoverSourceGroup(const FileSystemPtr &);
    ProductStatus PublishSourceGroupRequest(const FilePath &request);
} // namespace sky
