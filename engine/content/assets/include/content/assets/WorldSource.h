#pragma once

#include <framework/world/World.h>

namespace sky {
    class JsonInputArchive;
    class JsonOutputArchive;

    void SaveWorldJson(const World &world, JsonOutputArchive &archive);
    // Replaces output only on success; the new world still requires Build before simulation.
    bool LoadWorldJson(JsonInputArchive &archive, WorldPtr &out, std::string &error, bool skipMetadataOnlyComponents = false);
} // namespace sky
