#pragma once

#include <content/scene/SceneTypes.h>

#include <string>

namespace sky {
    class Any;
    struct WorldAssetData;
}

namespace sky::scene {
    class SceneStage;

    // Strict fail-closed lowering: compiles a composed native SceneStage into runtime binary WorldAssetData.
    bool CompileSceneStageToWorld(const SceneStage &stage, WorldAssetData &out, std::string &error);

    // Populates a native SceneStage from decoded WorldAssetData (or legacy flat .world JSON).
    bool ExportWorldAssetToSceneStage(const WorldAssetData &data, SceneStage &stage, std::string &error);
    bool UpgradeLegacyWorldJsonToStage(const std::string &legacyWorldJson, SceneStage &stage, std::string &error);

    // Reads a single component's persistent data from a composed prim for incremental live World sync.
    bool CompileComposedComponent(const ComposedPrim &prim,
                                  const std::string  &componentName,
                                  Uuid               &outComponentType,
                                  Any                &outPersistentData,
                                  std::string        &error);

} // namespace sky::scene
