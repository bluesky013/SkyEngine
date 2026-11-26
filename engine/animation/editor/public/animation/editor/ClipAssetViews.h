#pragma once

namespace sky {
    class SerializationContext;
} // namespace sky

namespace sky::content::editor {

    void ReflectContentAssetViews(sky::SerializationContext *context);
    void RegisterContentAssetViews();
    void UnregisterContentAssetViews();

} // namespace sky::content::editor
