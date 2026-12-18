//
// Mesh cook build config + bundle presets (mirrors ImageBuildConfig.h).
//

#pragma once

#include <core/util/Uuid.h>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sky::aurora::cook {

    struct MeshCookStatus;
    struct CookMeshSource;

    struct MeshBuildConfig {
        Uuid     defaultMaterial;
        bool     tangents         = true;  // keep tangent attribute when the source has one
        bool     optimize         = true;  // meshopt vertex cache / overdraw / vertex fetch
        bool     skinning         = true;  // emit independent Skin and Skeleton products for skinned sources
        uint32_t lodLevels        = 1;     // total LODs (1..8); >1 auto-simplifies via meshopt_simplify
        float    lodTargetRatio   = 0.5f;  // target triangle ratio per successive LOD level
        float    lodTargetError   = 0.02f; // meshopt_simplify base target error
        float    lodDistanceScale = 4.0f;  // switch distance = bounds.radius * lodDistanceScale * 2^(level-1)
    };

    MeshCookStatus ResolveMeshMaterials(const MeshBuildConfig &config, uint32_t slotCount, std::span<const Uuid> supplied, std::vector<Uuid> &out);

    MeshCookStatus ResolveMeshSourceMaterials(const MeshBuildConfig          &config,
                                              std::span<const CookMeshSource> sources,
                                              std::string_view                bindings,
                                              std::vector<std::vector<Uuid>> &out);

    struct MeshBuildPresets {
        std::string                            defaultBundle = "common";
        std::map<std::string, MeshBuildConfig> bundles{{"common", {}}};
        std::string                            loadError;

        MeshCookStatus LoadJson(std::string_view text);

        // resolves the config for a requested bundle; unknown keys fall back to
        // defaultBundle. Returns nullptr only when no bundles exist at all.
        const MeshBuildConfig *Resolve(const std::string &requested, std::string &resolvedKey) const;
    };

} // namespace sky::aurora::cook
