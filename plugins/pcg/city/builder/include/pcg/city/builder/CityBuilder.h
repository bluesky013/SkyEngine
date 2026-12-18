//
// Created on 2026/12/02.
//

#pragma once

#include <atomic>
#include <filesystem>
#include <framework/asset/AssetProduct.h>

namespace sky::pcg::city {
    struct CityBuildRequest {
        std::filesystem::path   project, document, stage;
        bool                    publish = false, planOnly = false;
        const std::atomic_bool *cancelled = nullptr;
    };
    struct CityBuildReport {
        uint64_t    cells = 0, actors = 0, triangles = 0, sourceGlbBytes = 0;
        uint64_t    hlodClusters = 0, hlod2Clusters = 0, instancedBatches = 0;
        double      planMilliseconds = 0, geometryMilliseconds = 0, sourceMilliseconds = 0;
        std::string planningDigest, geometryDigest;
    };
    // Stage must be a new directory outside the active asset tree. Publication reuses Framework's source transaction.
    ProductStatus BuildCity(const CityBuildRequest &request, CityBuildReport &report);
} // namespace sky::pcg::city
