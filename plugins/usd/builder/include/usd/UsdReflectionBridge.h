#pragma once

#include <usd/UsdTypes.h>

#include <functional>
#include <string>
#include <string_view>

namespace sky {
    class Any;
    struct TypeInfoRT;
}

namespace sky::usd {
    class UsdSceneStage;

    struct UsdReflectionOptions {
        bool                                     sparse = false;
        std::function<std::string(const Uuid &)> formatAssetRef;
        std::function<Uuid(const std::string &)> resolveAssetRef;
    };

    // Generic bidirectional conversion between SkyEngine reflected values and readable OpenUSD attributes.
    bool   CanRepresentReflectedTypeInUsd(const TypeInfoRT *type);
    Status WriteReflectedValueToUsd(UsdSceneStage              &stage,
                                    const std::string          &primPath,
                                    const std::string          &attrPath,
                                    const Any                  &value,
                                    const UsdReflectionOptions &options = {});

    Status WriteReflectedObjectToUsd(UsdSceneStage              &stage,
                                     const std::string          &primPath,
                                     std::string_view            attrPrefix,
                                     const Any                  &object,
                                     const UsdReflectionOptions &options = {});

    Status ReadReflectedObjectFromUsd(const UsdSceneStage        &stage,
                                      const std::string          &primPath,
                                      std::string_view            attrPrefix,
                                      const TypeInfoRT           *type,
                                      Any                        &out,
                                      const UsdReflectionOptions &options = {});

    // Default project-aware asset reference formatter/resolver backed by AssetDataBase + AssetManager.
    std::string          FormatProjectAssetRef(const Uuid &id);
    Uuid                 ResolveProjectAssetUuid(const std::string &ref);
    UsdReflectionOptions MakeProjectReflectionOptions(bool sparse = false);

} // namespace sky::usd
