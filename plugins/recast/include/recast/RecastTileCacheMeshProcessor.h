//
// Created by blues on 2024/10/29.
//

#pragma once

#include <navigation/NaviQueryTypes.h>

#include <DetourTileCache.h>
#include <cstdint>
#include <vector>

namespace sky::ai {

    class RecastTileCacheMeshProcessor : public dtTileCacheMeshProcess {
    public:
        RecastTileCacheMeshProcessor()           = default;
        ~RecastTileCacheMeshProcessor() override = default;

        void SetOffMeshLinks(const std::vector<NaviOffMeshLink> &links)
        {
            offMeshLinks = links;
        }
        const std::vector<NaviOffMeshLink> &GetOffMeshLinks() const
        {
            return offMeshLinks;
        }

    private:
        void process(struct dtNavMeshCreateParams *params, uint8_t *polyAreas, uint16_t *polyFlags) override;

        std::vector<NaviOffMeshLink> offMeshLinks;

        // Per-tile scratch buffers populated synchronously inside tileCache->buildNavMeshTile.
        std::vector<float>    scratchVerts;
        std::vector<float>    scratchRad;
        std::vector<uint8_t>  scratchDir;
        std::vector<uint8_t>  scratchAreas;
        std::vector<uint16_t> scratchFlags;
        std::vector<uint32_t> scratchUserIds;
    };

} // namespace sky::ai
