//
// Created on 2026/12/02.
//

#pragma once

#include <core/math/PlanarGeometry.h>
#include <core/math/SpatialPath.h>
#include <pcg/city/CityTypes.h>

namespace sky::pcg::city::v2 {
    struct BudgetLimits {
        // Per-shape physics chunking invariants (Jolt convex hull and compound limits).
        static constexpr size_t MAX_CONVEX_VERTICES   = 64;
        static constexpr size_t MAX_COMPOUND_CHILDREN = 64;
    };
    using Point2 = geometry::Point2;
    using Ring   = geometry::Ring;
    struct Diagnostic {
        std::string stage, code, entity, field, message;
        std::string Describe() const;
    };
    struct Node {
        std::string id;
        Point2      position{};
        double      elevation = 0;
    };
    struct Road {
        std::string       id, start, end;
        path::SpatialPath path;
        double            width = 8, sidewalk = 3;
        uint32_t          rank     = 0;
        bool              elevated = false;
    };
    enum class SubdivisionMode : uint8_t { PERIMETER, OBB_RECURSIVE, END };
    enum class DistrictKind : uint8_t { CBD, COMMERCIAL, RESIDENTIAL, INDUSTRIAL, PARK, CIVIC, WATERFRONT, END };
    enum class RoofStyle : uint8_t { FLAT, PARAPET, STEPPED, GABLED, END };
    enum class FootprintShape : uint8_t { RECT, L_SHAPE, U_SHAPE, COURTYARD, END };
    struct PlanningProfile {
        path::SamplingOptions sampling;
        double                frontage = 14, depth = 14, cornerWidth = 7, setback = 1, curbHeight = .15;
        // 0 means unlimited parcels.
        uint32_t              maxParcels  = 0;
        SubdivisionMode       subdivision = SubdivisionMode::PERIMETER;
        double                maxGrade    = 0;
    };
    struct Network {
        std::vector<Node> nodes;
        std::vector<Road> roads;
        uint64_t          seed = 1;
        PlanningProfile   profile;
    };
    struct Frontage {
        std::string road;
        uint32_t    rank = 0;
        double      from = 0, to = 0;
        Point2      a{}, b{};
    };
    struct Lot {
        std::string           id, block;
        Ring                  polygon, footprint;
        std::vector<Frontage> fronts;
        uint32_t              primary         = 0;
        bool                  corner          = false;
        double                baseElevation   = 0;
        double                foundationDepth = 0;
        DistrictKind          district        = DistrictKind::COMMERCIAL;
    };
    struct StripSlice {
        Point2 right{};
        Point2 left{};
        double distance  = 0;
        double elevation = 0;
    };
    struct SidewalkStrip {
        Ring                curb;
        Ring                buildable;
        std::vector<double> distances;
        std::vector<double> elevations;
    };
    struct CityBlock {
        std::string                id;
        Ring                       roadBoundary, curb, buildable, courtyard;
        std::vector<Ring>          reserved;
        std::vector<SidewalkStrip> sidewalks;
        std::vector<double>        buildableElevations;
        DistrictKind               district = DistrictKind::COMMERCIAL;
        bool                       isPark   = false;
        bool                       isWater  = false;
    };
    struct RoadStrip {
        std::string             id;
        Ring                    polygon;
        std::vector<StripSlice> slices;
        std::vector<double>     vertexElevations;
    };
    struct Layout {
        std::vector<RoadStrip> roadSurfaces;
        std::vector<CityBlock> blocks;
        std::vector<Lot>       lots;
    };
    enum class ModuleRole : uint8_t { WALL, WINDOW, SHOP, ENTRANCE, CORNER, ROOF, END };
    enum class BuildingRuleVersion : uint32_t { V1 = 1, V2 = 2, END };
    struct Module {
        std::string token, family;
        ModuleRole  role  = ModuleRole::WALL;
        double      width = 3, height = 3, depth = .3, weight = 1;
    };
    struct Family {
        std::string  id, wallMaterial;
        uint32_t     minFloors = 3, maxFloors = 6;
        double       floorHeight = 3, groundHeight = 4, bay = 3, fillerMax = 2;
        DistrictKind district          = DistrictKind::END;
        RoofStyle    roofStyle         = RoofStyle::FLAT;
        bool         allowSetbackTower = false;
        uint32_t     podiumFloors      = 3;
        double         towerInsetRatio   = 0.2;
        double         parapetHeight     = 0.0;
        FootprintShape footprintShape    = FootprintShape::RECT;
    };
    struct Placement {
        std::string id, building, module;
        path::Point position{};
        double      yaw = 0;
    };
    struct MassTier {
        Ring        footprint;
        double      bottomHeight = 0;
        double      topHeight    = 0;
        std::string material;
    };
    struct Mass {
        std::string           id, family, material;
        Ring                  footprint;
        uint32_t              floors = 0;
        double                height = 0, groundHeight = 0;
        double                baseElevation   = 0;
        double                foundationDepth = 0;
        DistrictKind          district        = DistrictKind::COMMERCIAL;
        RoofStyle             roofStyle       = RoofStyle::FLAT;
        double                parapetHeight   = 0;
        FootprintShape        footprintShape  = FootprintShape::RECT;
        std::vector<MassTier> tiers;
    };
    struct BuildingLayout {
        std::vector<Mass>      buildings;
        std::vector<Placement> placements;
    };
    struct ConvexBody {
        std::string              id;
        std::vector<path::Point> points;
        CellKey                  cell{0, 0};
    };
    struct SurfaceMaterials {
        std::string asphalt = "asphalt", paving = "paving", curb = "curb", grass = "grass", roof = "roof", water = "water";
    };
    struct AssemblyOptions {
        // 0 keeps all surfaces in a single {0, 0} cell; > 0 partitions geometry into spatial cells.
        double cellSize       = 0.0;
        bool   recenterCells  = false;
        bool   emitCollisions = true;
    };
    struct HlodProxyBox {
        std::array<double, 3> min{};
        std::array<double, 3> max{};
        std::string           wallMaterial;
        std::string           roofMaterial;
        CellKey               cell{0, 0};
        bool                  flatOnly = false;
    };
    struct Assembly {
        CityGeometryResult        geometry;
        std::vector<ConvexBody>   collisions;
        std::vector<Placement>    placements;
        std::vector<HlodProxyBox> hlodBoxes;
    };
    // Carves a convex 4-vertex lot footprint into an L-shape, U-shape, or Courtyard C-wing polygon.
    bool CarveBuildingFootprint(const Ring &quadFootprint, FootprintShape shape, double wingFraction, Ring &out);

    bool BuildRoadLayout(const Network &network, Layout &output, Diagnostic &error);
    bool BuildBuildingLayout(const std::vector<Lot>    &lots,
                             const std::vector<Module> &modules,
                             const std::vector<Family> &families,
                             uint64_t                   seed,
                             BuildingRuleVersion        ruleVersion,
                             BuildingLayout            &output,
                             Diagnostic                &error);
    bool BuildAssembly(const Layout           &layout,
                       const BuildingLayout   &buildings,
                       double                  curbHeight,
                       Assembly               &output,
                       Diagnostic             &error,
                       const SurfaceMaterials &materials = {},
                       const AssemblyOptions  &options   = {});
} // namespace sky::pcg::city::v2
