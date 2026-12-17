#pragma once

#include <content/scene/SceneTypes.h>

#include <functional>
#include <string>
#include <string_view>

namespace sky {
    class Any;
    struct TypeInfoRT;
} // namespace sky

namespace sky::scene {

    struct SceneReflectionOptions {
        bool                                     sparse = false;
        std::function<std::string(const Uuid &)> formatAssetRef;
        std::function<Uuid(const std::string &)> resolveAssetRef;
    };

    bool CanRepresentReflectedType(const TypeInfoRT *type);

    SceneStatus ReflectedValueToSceneValue(const Any &value, SceneValue &out, const SceneReflectionOptions &options = {});
    SceneStatus SceneValueToReflectedValue(const SceneValue           &value,
                                           const TypeInfoRT           *targetType,
                                           Any                        &out,
                                           const SceneReflectionOptions &options = {});

    SceneStatus WriteReflectedObjectToFields(const Any                    &object,
                                             SceneValueObject             &outFields,
                                             const SceneReflectionOptions &options = {});
    SceneStatus ReadReflectedObjectFromFields(const SceneValueObject       &fields,
                                              const TypeInfoRT             *type,
                                              Any                          &out,
                                              const SceneReflectionOptions &options = {});

    // Default project-aware asset reference formatter/resolver backed by AssetDataBase + AssetManager.
    std::string            FormatProjectAssetRef(const Uuid &id);
    Uuid                   ResolveProjectAssetUuid(const std::string &ref);
    SceneReflectionOptions MakeProjectReflectionOptions(bool sparse = false);

    std::string ResolveComponentNameByType(const Uuid &componentType);
    Uuid        ResolveComponentTypeByName(std::string_view componentName);

} // namespace sky::scene
