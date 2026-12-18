#pragma once

namespace sky {
    class SerializationContext;
}

namespace sky::animation::editor {

    void ReflectAnimationAssetViews(SerializationContext *context);
    void RegisterAnimationAssetViews();
    void UnregisterAnimationAssetViews();

} // namespace sky::animation::editor
