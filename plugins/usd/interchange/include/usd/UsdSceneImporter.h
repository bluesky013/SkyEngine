#pragma once

#include <content/scene/SceneInterchange.h>

namespace sky::usd {

    // One-shot importer converting an OpenUSD stage (.usda/.usd) into a native SkyEngine layered .world scene.
    class UsdSceneImporter final : public scene::ISceneImporter {
    public:
        std::string              FormatId() const override;
        std::string              DisplayName() const override;
        std::vector<std::string> Extensions() const override;
        scene::SceneImportResult ImportToLayeredWorld(const scene::SceneImportOptions &options) const override;
    };

} // namespace sky::usd
