#pragma once

#include <framework/asset/AssetBuilder.h>

namespace sky::animation {

    class SkeletonBuilder final : public AssetBuilder {
    public:
        const std::vector<std::string> &GetExtensions() const override
        {
            static const std::vector<std::string> kExts = {".skeleton"};
            return kExts;
        }
        std::string_view QueryType(const std::string &ext) const override;
        void             Request(const AssetBuildRequest &request, AssetBuildResult &result) override;
    };

} // namespace sky::animation
