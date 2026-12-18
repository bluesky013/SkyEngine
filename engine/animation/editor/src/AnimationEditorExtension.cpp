#include <animation/editor/AnimationEditorExtension.h>

#include <animation/assets/AnimationComponentData.h>
#include <animation/editor/AnimationAssetViews.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <framework/world/Component.h>

namespace sky::animation::editor {

    const char *AnimationEditorExtension::GetName() const
    {
        return "AnimationEditor";
    }

    void AnimationEditorExtension::Register()
    {
        sky::editor::PropertyUiMetaRegistry::Get()
            ->ForType(MakeComponentTypeId("AnimationComponentData"))
            .Member("playRate", sky::editor::PropertyUiMeta{.rangeMin = 0.0});
        sky::editor::ComponentEditorRegistry::Get()->Register({
            .componentTypeId = MakeComponentTypeId(kAnimationComponentName),
            .menuCategory    = "Animation",
        });
        sky::editor::ComponentEditorRegistry::Get()->Register({
            .componentTypeId = MakeComponentTypeId(kSocketAttachmentComponentName),
            .menuCategory    = "Animation",
        });
        RegisterAnimationAssetViews();
    }

    void AnimationEditorExtension::Unregister()
    {
        UnregisterAnimationAssetViews();
        sky::editor::ComponentEditorRegistry::Get()->Unregister(MakeComponentTypeId(kSocketAttachmentComponentName));
        sky::editor::ComponentEditorRegistry::Get()->Unregister(MakeComponentTypeId(kAnimationComponentName));
        sky::editor::PropertyUiMetaRegistry::Get()->UnregisterType(MakeComponentTypeId("AnimationComponentData"));
    }

    std::vector<std::string> AnimationEditorExtension::GetIconDirectories() const
    {
        return {"icons/content"};
    }

} // namespace sky::animation::editor
