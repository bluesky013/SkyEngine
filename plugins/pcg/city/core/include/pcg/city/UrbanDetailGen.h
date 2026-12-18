//
// Created on 2026/12/16.
//

#pragma once

#include <array>
#include <cstdint>
#include <pcg/city/CityLayout.h>
#include <pcg/city/CityProcedural.h>
#include <pcg/city/ProceduralMesh.h>
#include <string>
#include <vector>

namespace sky::pcg::city::v2 {

    enum class UrbanDecalKind : uint32_t {
        SOLID        = 0,
        ROAD_STRIPE  = 1,
        RADIAL_STAIN = 2,
        END
    };

    // Plain-data decal descriptor matching Aurora SceneDecalDesc (unit box [-0.5, 0.5]^3 scaled by size and rotated by yaw).
    struct UrbanDecalPlacement {
        std::array<double, 3> position{0.0, 0.0, 0.0};
        double                yaw = 0.0;
        std::array<double, 3> size{1.0, 0.5, 1.0};
        std::array<float, 4>  color{1.f, 1.f, 1.f, 1.f};
        UrbanDecalKind        kind      = UrbanDecalKind::SOLID;
        uint32_t              sortOrder = 0;
    };

    // Plain-data street light placement ready for Aurora Clustered Forward Lighting.
    struct UrbanLightPlacement {
        std::array<double, 3> position{0.0, 0.0, 0.0};
        std::array<float, 3>  color{1.f, 0.86f, 0.65f};
        float                 intensity = 800.f;
        float                 range     = 22.f;
    };

    struct ExclusionBox2D {
        std::array<double, 2> min{0.0, 0.0};
        std::array<double, 2> max{0.0, 0.0};
    };

    struct ExclusionCorridor2D {
        std::vector<std::array<double, 2>> points;
        double                             halfWidth = 4.0;
    };

    struct UrbanExclusionZones {
        std::vector<ExclusionBox2D>      buildingBoxes;
        std::vector<ExclusionCorridor2D> roadCorridors;
    };

    struct RoadMarkingConfig {
        double dashSegmentLength   = 12.0;
        double stripeWidth         = 0.25;
        double crosswalkLength     = 3.2;
        double crosswalkInset      = 2.0;
        bool   emitCrosswalks      = true;
        bool   emitCenterStripes   = true;
    };

    struct StreetLightConfig {
        double lampSpacing   = 26.0;
        double lampHeight    = 6.8;
        double curbOffset    = 0.8;
        float  intensity     = 900.f;
        float  range         = 24.f;
    };

    struct RingViaductConfig {
        double radiusX       = 400.0;
        double radiusZ       = 400.0;
        double clearanceY    = 9.0;
        double deckWidth     = 16.0;
        uint32_t segments    = 32;
        double pierSpacing   = 32.0;
        double groundY       = 0.0;
    };

    // Generates road centerline stripes and intersection crosswalk zebra decals from Layout road strips.
    std::vector<UrbanDecalPlacement> GenerateRoadMarkingDecals(const Layout &layout, const RoadMarkingConfig &config = {});

    // Generates sidewalk streetlamp point lights for Clustered Forward Lighting.
    std::vector<UrbanLightPlacement> GenerateStreetLightPlacements(const Layout &layout, const StreetLightConfig &config = {});

    // Extracts road corridors and building footprints for VegetationExclusionMask integration.
    UrbanExclusionZones GenerateUrbanExclusionZones(const Layout &layout, const BuildingLayout &buildings, double margin = 1.0);

    // Sweeps 3D bridge structures over river corridors and elevated roads into ProcMesh.
    uint32_t GenerateBridgesAndViaducts(const Network &network, const ProceduralCityParams &params, ProcMesh &outMesh);

    // Generates a closed elevated ring-road viaduct loop with piers & railings around city center.
    bool GenerateRingViaductMesh(const RingViaductConfig &config, ProcMesh &outMesh);

} // namespace sky::pcg::city::v2
