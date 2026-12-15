//
// Aurora procedural mesh builder: cooks declarative .skymesh JSON recipes
// directly into AuroraMesh products without external DCC/Assimp round-trips.
//

#pragma once

#include <aurora/cook/mesh/MeshBuildConfig.h>
#include <framework/asset/AssetBuilder.h>

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sky::aurora {

    class AuroraProceduralMeshBuilder : public AssetBuilder {
    public:
        explicit AuroraProceduralMeshBuilder(std::shared_ptr<cook::MeshBuildPresets> config = std::make_shared<cook::MeshBuildPresets>())
            : presets(config ? std::move(config) : std::make_shared<cook::MeshBuildPresets>())
        {
        }

        ~AuroraProceduralMeshBuilder() override = default;

        const std::vector<std::string> &GetExtensions() const override
        {
            return extensions;
        }
        uint32_t GetVersion() const override
        {
            return 1;
        }
        bool IsPlatformDependent() const override
        {
            return false;
        }
        std::string_view QueryType(const std::string &) const override;
        std::vector<FilePath> ConfigurationFiles() const override
        {
            return {FilePath("mesh_build_presets.json")};
        }
        void LoadConfig(const FileSystemPtr &cfg) override;
        void Request(const AssetBuildRequest &request, AssetBuildResult &result) override;

    private:
        std::vector<std::string>                extensions = {".skymesh"};
        std::shared_ptr<cook::MeshBuildPresets> presets;
    };

} // namespace sky::aurora
