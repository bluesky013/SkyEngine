#pragma once

#include <framework/asset/AssetBuilder.h>

namespace sky::usd {

    class UsdSceneBuilder final : public AssetBuilder {
    public:
        const std::vector<std::string> &GetExtensions() const override;
        std::string_view                QueryType(const std::string &ext) const override;
        bool                            IsPrimarySource(const FileSystemPtr &fs, const FilePath &path) const override;
        bool CollectAdditionalInputFiles(const FileSystemPtr &fs, const FilePath &path, std::vector<std::string> &outAbsolutePaths) const override;
        void Request(const AssetBuildRequest &request, AssetBuildResult &result) override;
    };

} // namespace sky::usd
