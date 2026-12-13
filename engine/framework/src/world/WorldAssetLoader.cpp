#include <framework/world/IWorldAssetLoader.h>

#include <framework/interface/Interface.h>
#include <framework/world/World.h>

namespace sky {
    bool LoadWorldAsset(std::string_view path, WorldPtr &out, std::string &error)
    {
        error.clear();
        const auto *loader = Interface<IWorldAssetLoader>::Get()->GetApi();
        if (!loader) {
            error = "World loading service is unavailable";
            return false;
        }
        WorldPtr candidate;
        if (!loader->Load(path, candidate, error))
            return false;
        if (!candidate) {
            error = "World loading service returned no world";
            return false;
        }
        out = std::move(candidate);
        return true;
    }
} // namespace sky
