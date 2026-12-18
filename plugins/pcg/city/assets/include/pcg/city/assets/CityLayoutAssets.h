//
// Created on 2026/12/02.
//

#pragma once

#include <pcg/city/CityLayout.h>
#include <pcg/city/CityProcedural.h>
#include <string_view>

namespace sky {
    class SerializationContext;
}
namespace sky::pcg::city {
    struct CityBuildDocument;
}
namespace sky::pcg::city::v2 {
    struct NodeSource {
        std::string id;
        double      x = 0, z = 0, y = 0;
    };
    struct RoadSource {
        std::string id, start, end, pathSource;
        double      width = 8, sidewalk = 3;
        uint32_t    rank = 0;
    };
    struct RecipeSource {
        uint32_t                schema        = 1;
        uint64_t                seed          = 1;
        bool                    useProcedural = false;
        ProceduralCityParams    procedural;
        std::vector<NodeSource> nodes;
        std::vector<RoadSource> roads;
    };
    struct ModuleSource {
        Module      descriptor;
        std::string source, uuid, statistics;
    };
    struct SamplingSource {
        double   absoluteLengthError = .001, relativeLengthError = .00001, chordError = .005, maxTangentAngle = .05235987755982989, maxStep = 2;
        uint32_t maxSamples = 8192, maxDepth = 20;
    };
    struct PlanningSource {
        SamplingSource  sampling;
        double          frontage = 14, depth = 14, cornerWidth = 7, setback = 1, curbHeight = .15;
        uint32_t        maxParcels  = 0;
        SubdivisionMode subdivision = SubdivisionMode::PERIMETER;
        double          maxGrade    = 0;
        PlanningProfile ToCore() const
        {
            return {{sampling.absoluteLengthError, sampling.relativeLengthError, sampling.chordError, sampling.maxTangentAngle, sampling.maxStep,
                     sampling.maxSamples, sampling.maxDepth},
                    frontage,
                    depth,
                    cornerWidth,
                    setback,
                    curbHeight,
                    maxParcels,
                    subdivision,
                    maxGrade};
        }
    };
    struct ProfileSource {
        uint32_t                  schema = 2;
        PlanningSource            planning;
        std::string               mode = "masses";
        std::vector<Family>       families;
        std::vector<ModuleSource> modules;
        std::vector<std::string>  selectedLots;
        StreetFurnitureConfig     streetFurniture;
    };
    bool DecodeRecipeSource(std::string_view text, RecipeSource &output, std::string &error);
    bool DecodeProfileSource(std::string_view text, ProfileSource &output, std::string &error);
    bool ResolveBuildingRuleVersion(const CityBuildDocument &document, BuildingRuleVersion &output, std::string &error);
    void RegisterLayoutAssets(SerializationContext *context);
} // namespace sky::pcg::city::v2
