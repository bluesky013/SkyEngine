#pragma once

#include <core/template/ReferenceObject.h>

#include <string>
#include <string_view>

namespace sky {
    class World;
    using WorldPtr = CounterPtr<World>;

    class IWorldAssetLoader {
    public:
        virtual ~IWorldAssetLoader() = default;
        // Returns a built, stopped world. Failure preserves the caller's existing world.
        virtual bool Load(std::string_view path, WorldPtr &out, std::string &error) const = 0;
    };
    bool LoadWorldAsset(std::string_view path, WorldPtr &out, std::string &error);
} // namespace sky
