//
// Created on 2026/12/15.
//

#pragma once

#include <pcg/city/CityLayout.h>

namespace sky::pcg::city::v2 {
    struct ProceduralCityParams {
        // City extent is fully caller-configured; defaults represent a small neighborhood.
        double          widthMeters              = 400.0;
        double          depthMeters              = 400.0;
        double          blockSpanX               = 100.0;
        double          blockSpanZ               = 100.0;
        uint32_t        arterialEvery            = 4;
        uint32_t        collectorEvery           = 2;
        double          arterialWidth            = 18.0;
        double          arterialSidewalk         = 4.0;
        double          collectorWidth           = 12.0;
        double          collectorSidewalk        = 3.0;
        double          localWidth               = 8.0;
        double          localSidewalk            = 2.5;
        double          organicJitter            = 0.0;
        double          curveOffset              = 0.0;
        double          elevationAmplitude       = 0.0;
        double          elevationWavelength      = 600.0;
        bool            enableRiver              = false;
        double          riverCenterZ             = 0.0;
        double          riverHalfWidth           = 35.0;
        uint32_t        bridgeSpacingBlocks      = 3;
        double          cbdRadiusFraction        = 0.28;
        double          commercialRadiusFraction = 0.52;
        double          industrialSectorAngle    = 0.7;
        double          parkFraction             = 0.12;
        uint64_t        seed                     = 1;
        PlanningProfile profile;
    };

    struct StreetFurnitureConfig {
        std::string lampToken;
        std::string treeToken;
        std::string benchToken;
        std::string signalToken;
        std::string parkTreeToken;
        double      lampSpacing     = 24.0;
        double      treeSpacing     = 18.0;
        double      benchSpacing    = 36.0;
        double      parkTreeSpacing = 14.0;
        double      curbOffset      = 0.7;
        double      cornerClearance = 8.0;
    };

    bool GenerateProceduralCityNetwork(const ProceduralCityParams &params, Network &output, Diagnostic &error);
    void AssignProceduralDistricts(const ProceduralCityParams &params, Layout &layout);
    bool BuildStreetFurniture(const Layout                &layout,
                              const StreetFurnitureConfig &config,
                              uint64_t                     seed,
                              std::vector<Placement>      &output,
                              Diagnostic                  &error);
} // namespace sky::pcg::city::v2
