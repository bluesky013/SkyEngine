#pragma once

#include <aurora/cook/mesh/MeshBuildConfig.h>
#include <framework/asset/AssetBuilder.h>

#include <memory>

namespace sky::aurora {

    // Cooks declarative `.skinrig` JSON recipes into AuroraMesh + AuroraSkin (+ optional AuroraSkeleton)
    // using Animation.Authoring.Static's AutoSkinning kernel and Aurora's MeshAssembler.
    class AuroraSkinRigBuilder final : public AssetBuilder {
    public:
        explicit AuroraSkinRigBuilder(std::shared_ptr<cook::MeshBuildPresets> inPresets = std::make_shared<cook::MeshBuildPresets>())
            : presets(std::move(inPresets))
        {
        }
        ~AuroraSkinRigBuilder() override = default;

        const std::vector<std::string> &GetExtensions() const override
        {
            static const std::vector<std::string> kExts = {".skinrig"};
            return kExts;
        }
        std::string_view QueryType(const std::string &ext) const override;
        void             LoadConfig(const FileSystemPtr &cfg) override;
        void             Request(const AssetBuildRequest &request, AssetBuildResult &result) override;

    private:
        std::shared_ptr<cook::MeshBuildPresets> presets;
    };

} // namespace sky::aurora
