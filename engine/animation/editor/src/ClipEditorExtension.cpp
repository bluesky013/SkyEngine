#include <animation/editor/ClipEditorExtension.h>

#include <animation/assets/AnimationComponentData.h>
#include <animation/editor/ClipAssetViews.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <framework/world/Component.h>

#include <vector>

namespace sky::content::editor {

    const char *ContentEditorExtension::GetName() const
    {
        return "ContentEditor";
    }

    void ContentEditorExtension::Register()
    {
        sky::editor::PropertyUiMetaRegistry::Get()
            ->ForType(MakeComponentTypeId("AnimationComponentData"))
            .Member("playRate", sky::editor::PropertyUiMeta{.rangeMin = 0.0});
        sky::editor::ComponentEditorRegistry::Get()->Register({
            .componentTypeId = MakeComponentTypeId(sky::animation::kAnimationComponentName),
            .menuCategory    = "Animation",
        });
        RegisterContentAssetViews();
    }

    void ContentEditorExtension::Unregister()
    {
        UnregisterContentAssetViews();
        sky::editor::ComponentEditorRegistry::Get()->Unregister(MakeComponentTypeId(sky::animation::kAnimationComponentName));
        sky::editor::PropertyUiMetaRegistry::Get()->UnregisterType(MakeComponentTypeId("AnimationComponentData"));
    }

    std::vector<std::string> ContentEditorExtension::GetIconDirectories() const
    {
        return {"icons/content"};
    }

} // namespace sky::content::editor
