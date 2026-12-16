#pragma once

#include <content/scene/SceneInterchange.h>

#include <string>

namespace sky::usd::editor_ext {

    inline constexpr const char *ACTION_EXPORT_USD_LAYERED   = "file.export.usd.layered";
    inline constexpr const char *ACTION_EXPORT_USD_FLATTENED = "file.export.usd.flattened";
    inline constexpr const char *ACTION_IMPORT_USD           = "file.import.usd";

    // Registers USD export/import actions in EditorActionRegistry (File -> Export / Import).
    bool RegisterUsdEditorActions();
    void UnregisterUsdEditorActions();

    // Direct programmatic entry points shared by menu actions and tests.
    scene::SceneExportResult ExportActiveSceneToUsd(scene::SceneExportMode mode, const std::string &outputPathOverride = {});
    scene::SceneImportResult ImportUsdSceneToWorld(const std::string &inputUsdPath,
                                                   const std::string &outputWorldPath,
                                                   bool               openInEditor = true);

} // namespace sky::usd::editor_ext
