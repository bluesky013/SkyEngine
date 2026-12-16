#pragma once

#include <content/scene/SceneInterchange.h>
#include <editor/core/extension/EditorExtension.h>

#include <string>

namespace sky::usd::editor_ext {

    inline constexpr const char *ACTION_EXPORT_USD_LAYERED   = "file.export.usd.layered";
    inline constexpr const char *ACTION_EXPORT_USD_FLATTENED = "file.export.usd.flattened";

    bool IsUsdExportReady();
    void UnregisterUsdEditorActions();

    // EditorExtension staged into EditorExtensionRegistry by UsdEditorModule so export actions survive host setup.
    editor::EditorExtensionPtr CreateUsdEditorExtension();

    scene::SceneExportResult ExportActiveSceneToUsd(scene::SceneExportMode mode, const std::string &outputPathOverride = {});

} // namespace sky::usd::editor_ext
