#pragma once

#include <string>

namespace sky {
    struct WorldAssetData;
}

namespace sky::usd {
    class UsdSceneStage;

    // Offline lowering: compiles a composed OpenUSD stage directly into runtime binary WorldAssetData.
    bool CompileUsdStageToWorld(const UsdSceneStage &stage, WorldAssetData &out, std::string &error);

    // Converts a WorldAssetData (or legacy .world JSON) into a readable OpenUSD stage.
    bool ExportWorldAssetToUsd(const WorldAssetData &data, UsdSceneStage &stage, std::string &error);
    bool ImportLegacyWorldJsonToUsd(const std::string &worldJson, UsdSceneStage &stage, std::string &error);

} // namespace sky::usd
