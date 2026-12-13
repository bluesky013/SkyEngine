#pragma once

#include <aurora/editor/AuroraEditorExport.h>
#include <core/util/Uuid.h>
#include <editor/core/preferences/PreferenceResult.h>

namespace sky {
    class SerializationContext;
}
namespace sky::aurora::editor {
    struct MeshCreationSettings {
        Uuid material;
    };
    AURORA_EDITOR_API void                          ReflectMeshCreationSettings(SerializationContext *context);
    AURORA_EDITOR_API sky::editor::PreferenceResult ValidateMeshCreationSettings(const MeshCreationSettings &settings);
} // namespace sky::aurora::editor
