#pragma once

#include <content/scene/SceneInterchange.h>

namespace sky::usd {

    // Exports a native layered sky::scene::SceneStage to OpenUSD (.usda) in Layered or Flattened mode.
    class UsdSceneExporter final : public scene::ISceneExporter {
    public:
        std::string              FormatId() const override;
        std::string              DisplayName() const override;
        std::vector<std::string> Extensions() const override;
        scene::SceneExportResult ExportStage(const scene::SceneStage &stage, const scene::SceneExportOptions &options) const override;
    };

} // namespace sky::usd
