//
// Aurora mesh builder: AssetBuilder implementation cooking mesh sources
// (gltf/glb/fbx/obj) into an atomic Mesh/Skin/Skeleton product group.
//

#pragma once

#include <aurora/cook/mesh/MeshBuildConfig.h>
#include <framework/asset/AssetBuilder.h>

#include <string>
#include <string_view>
#include <vector>

namespace sky::aurora {

    class AuroraMeshBuilder : public AssetBuilder {
    public:
        explicit AuroraMeshBuilder(std::shared_ptr<cook::MeshBuildPresets> config = std::make_shared<cook::MeshBuildPresets>())
            : presets(config ? std::move(config) : std::make_shared<cook::MeshBuildPresets>())
        {
        }

        ~AuroraMeshBuilder() override = default;

        const std::vector<std::string> &GetExtensions() const override
        {
            return extensions;
        }
        std::string_view      QueryType(const std::string &) const override;
        std::vector<FilePath> ConfigurationFiles() const override
        {
            return {FilePath("mesh_build_presets.json")};
        }
        void          LoadConfig(const FileSystemPtr &cfg) override;
        void          Request(const AssetBuildRequest &request, AssetBuildResult &result) override;
        ProductStatus InspectProductStatistics(const AssetBuildRequest &request, std::string &output) const override;

    private:
        std::vector<std::string>                extensions = {".gltf", ".glb", ".fbx", ".obj"};
        std::shared_ptr<cook::MeshBuildPresets> presets;
    };

} // namespace sky::aurora
