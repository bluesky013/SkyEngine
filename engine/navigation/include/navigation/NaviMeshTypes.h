//
// Created on 2026/09/21.
//

#pragma once

#include <navigation/NaviMesh.h>

#include <cstdint>
#include <vector>

namespace sky {
    class BinaryInputArchive;
    class BinaryOutputArchive;
    class SerializationContext;
} // namespace sky

namespace sky::ai {

    enum class NaviMeshExportMode : uint32_t { Tiled = 0, Full, END };

    struct NaviMeshBuildParams {
        static constexpr uint32_t VERSION_V1      = 1;
        static constexpr uint32_t CURRENT_VERSION = 2;

        NaviAgentConfig    agent;
        NaviMeshResolution resolution;
        AABB               bounds;
        float              maxSimplificationError = NaviDefaults::MAX_SIMPLIFICATION_ERROR;
        int32_t            borderSize             = 0;
        uint32_t           version                = CURRENT_VERSION;
        int32_t            tileVoxels             = 0;
        uint32_t           maxTiles               = NaviDefaults::MAX_TILES;
    };

    struct NaviMeshTilePayload {
        int32_t              tx    = 0;
        int32_t              ty    = 0;
        uint32_t             layer = 0;
        std::vector<uint8_t> data;
    };

    // Backend-agnostic nav mesh asset payload. Tiled mode carries addressable per-tile blobs plus build
    // params so a pager can load a subset; Full mode carries one monolithic blob.
    struct NaviMeshData {
        NaviMeshExportMode               mode = NaviMeshExportMode::Tiled;
        NaviMeshBuildParams              params;
        std::vector<NaviMeshTilePayload> tiles;
        std::vector<uint8_t>             fullData;
        std::vector<NaviOffMeshLink>     offMeshLinks;

        void Load(BinaryInputArchive &archive);
        void Save(BinaryOutputArchive &archive) const;

        static void Reflect(SerializationContext *context);
    };

} // namespace sky::ai
