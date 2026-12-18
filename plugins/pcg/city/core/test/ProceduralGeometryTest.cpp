//
// Created on 2026/12/16.
//

#include <pcg/city/CityLayout.h>
#include <pcg/city/CityProcedural.h>
#include <pcg/city/ProceduralMesh.h>
#include <pcg/city/UrbanDetailGen.h>

#include <cmath>
#include <gtest/gtest.h>
#include <numbers>

using namespace sky::pcg::city;
using namespace sky::pcg::city::v2;

namespace {
    Road MakeStraightRoad(const std::string &id, const Node &a, const Node &b, double width = 8.0, double sidewalk = 2.5, bool elevated = false)
    {
        Road r;
        r.id       = id;
        r.start    = a.id;
        r.end      = b.id;
        r.width    = width;
        r.sidewalk = sidewalk;
        r.elevated = elevated;
        const double dx = b.position[0] - a.position[0];
        const double dy = b.elevation - a.elevation;
        const double dz = b.position[1] - a.position[1];
        r.path.segments.push_back(
            {sky::path::SegmentKind::LINEAR,
             {{{a.position[0], a.elevation, a.position[1]},
               {a.position[0] + dx / 3.0, a.elevation + dy / 3.0, a.position[1] + dz / 3.0},
               {a.position[0] + dx * 2.0 / 3.0, a.elevation + dy * 2.0 / 3.0, a.position[1] + dz * 2.0 / 3.0},
               {b.position[0], b.elevation, b.position[1]}}}});
        return r;
    }
} // namespace

TEST(ProceduralGeometryTest, ExtrudeInsetBevelSweepAndTangentsProduceValidPbrGeometry)
{
    const Ring square{{0, 0}, {20, 0}, {20, 20}, {0, 20}};
    Ring       lShape;
    ASSERT_TRUE(CarveBuildingFootprint(square, FootprintShape::L_SHAPE, 0.4, lShape));
    EXPECT_EQ(lShape.size(), 6u);

    Ring inset;
    ASSERT_TRUE(InsetPolygon(lShape, 1.0, inset));
    EXPECT_EQ(inset.size(), 6u);

    Ring beveled;
    ASSERT_TRUE(BevelPolygonCorners(square, 2.0, 4, beveled));
    EXPECT_GT(beveled.size(), 12u);

    ProcMesh mesh;
    ASSERT_TRUE(ExtrudePolygon(lShape, 0.0, 18.0, "concrete", "roof", 4.0, mesh));
    EXPECT_GT(mesh.TriangleCount(), 12u);
    ComputeMeshTangents(mesh);

    for (const auto &[mat, verts] : mesh.primitives) {
        ASSERT_EQ(verts.size() % 3, 0u);
        for (const auto &v : verts) {
            const double nLen = std::hypot(v.normal[0], std::hypot(v.normal[1], v.normal[2]));
            const double tLen = std::hypot(v.tangent[0], std::hypot(v.tangent[1], v.tangent[2]));
            const double dot  = v.normal[0] * v.tangent[0] + v.normal[1] * v.tangent[1] + v.normal[2] * v.tangent[2];
            EXPECT_NEAR(nLen, 1.0, 1e-4);
            EXPECT_NEAR(tLen, 1.0, 1e-4);
            EXPECT_NEAR(dot, 0.0, 1e-3);
            EXPECT_TRUE(v.tangent[3] == 1.0 || v.tangent[3] == -1.0);
        }
    }

    CityCell cell;
    AppendProcMeshToCityCell(mesh, cell, "l_building");
    EXPECT_TRUE(cell.contains("concrete"));
    EXPECT_TRUE(cell.contains("roof"));
}

TEST(ProceduralGeometryTest, FacadeGridBridgeRingViaductAndRooftopScatterGenerateRichGeometry)
{
    const Ring footprint{{0, 0}, {24, 0}, {24, 18}, {0, 18}};

    ProcMesh       facade;
    FacadeGridSpec fspec;
    fspec.addBalconies = true;
    ASSERT_TRUE(BuildFacadeGridMesh(footprint, 0.0, 28.0, fspec, facade));
    EXPECT_TRUE(facade.primitives.contains(fspec.glassMaterial));
    EXPECT_TRUE(facade.primitives.contains(fspec.wallMaterial));
    EXPECT_TRUE(facade.primitives.contains(fspec.trimMaterial));
    EXPECT_GT(facade.TriangleCount(), 100u);

    const uint32_t roofCount = ScatterRooftopEquipment(footprint, 28.0, 42u, {}, facade);
    EXPECT_GT(roofCount, 0u);

    ProcMesh          viaduct;
    RingViaductConfig vcfg;
    vcfg.radiusX  = 250.0;
    vcfg.radiusZ  = 250.0;
    vcfg.segments = 24;
    ASSERT_TRUE(GenerateRingViaductMesh(vcfg, viaduct));
    EXPECT_GT(viaduct.TriangleCount(), 200u);
}

TEST(ProceduralGeometryTest, SupportsFiveWayPlazaCulDeSacAndElevatedViaductCrossing)
{
    // 5-way radial star plaza with an outer ring (forming 5 triangular/wedge blocks),
    // a degree-1 cul-de-sac spur off spoke_2, and an elevated viaduct crossing spoke_0 at y = 8m.
    Network net;
    net.profile.maxGrade    = 0.1;
    net.profile.subdivision = SubdivisionMode::OBB_RECURSIVE;
    net.nodes.push_back({"center", {0.0, 0.0}, 0.0});
    for (int i = 0; i < 5; ++i) {
        const double ang = (2.0 * std::numbers::pi * static_cast<double>(i)) / 5.0;
        const Node   spoke{"spoke_" + std::to_string(i), {std::cos(ang) * 120.0, std::sin(ang) * 120.0}, 0.0};
        net.nodes.push_back(spoke);
        net.roads.push_back(MakeStraightRoad("r_" + std::to_string(i), net.nodes[0], spoke, 8.0, 2.5, false));
    }
    for (int i = 0; i < 5; ++i) {
        net.roads.push_back(MakeStraightRoad("ring_" + std::to_string(i), net.nodes[1 + i], net.nodes[1 + ((i + 1) % 5)], 8.0, 2.5, false));
    }
    // Degree-1 cul-de-sac extending outward from spoke_2.
    const double ang2 = (2.0 * std::numbers::pi * 2.0) / 5.0;
    const Node   cul{"cul_de_sac", {std::cos(ang2) * 190.0, std::sin(ang2) * 190.0}, 0.0};
    net.nodes.push_back(cul);
    net.roads.push_back(MakeStraightRoad("r_cul", net.nodes[3], cul, 8.0, 2.5, false));

    // Elevated viaduct passing directly over spoke_0 at y = 8m (clearance >= 4m).
    const Node vA{"v_a", {60.0, -70.0}, 8.0};
    const Node vB{"v_b", {60.0, 70.0}, 8.0};
    net.nodes.push_back(vA);
    net.nodes.push_back(vB);
    net.roads.push_back(MakeStraightRoad("viaduct_0", vA, vB, 10.0, 2.0, true));

    Layout     layout;
    Diagnostic err;
    ASSERT_TRUE(BuildRoadLayout(net, layout, err)) << err.Describe();
    EXPECT_EQ(layout.blocks.size(), 5u);
    EXPECT_GE(layout.roadSurfaces.size(), 20u);
}

TEST(ProceduralGeometryTest, CarvesLUAndCourtyardFootprintsAndAssemblesValidConvexCollisions)
{
    const Ring quad{{0, 0}, {28, 0}, {28, 28}, {0, 28}};
    for (const FootprintShape shape : {FootprintShape::L_SHAPE, FootprintShape::U_SHAPE, FootprintShape::COURTYARD}) {
        Ring carved;
        ASSERT_TRUE(CarveBuildingFootprint(quad, shape, 0.36, carved));
        EXPECT_GE(carved.size(), 6u);

        BuildingLayout bl;
        Mass           m;
        m.id             = "b_" + std::to_string(static_cast<uint32_t>(shape));
        m.family         = "f";
        m.material       = "concrete_panel";
        m.footprint      = carved;
        m.floors         = 4;
        m.height         = 14.0;
        m.groundHeight   = 4.0;
        m.footprintShape = shape;
        bl.buildings.push_back(m);

        Assembly   asmOut;
        Diagnostic err;
        ASSERT_TRUE(BuildAssembly({}, bl, 0.15, asmOut, err)) << err.Describe();
        EXPECT_GT(asmOut.geometry.triangles, 12u);
        EXPECT_FALSE(asmOut.collisions.empty());
        for (const auto &body : asmOut.collisions) {
            EXPECT_LE(body.points.size(), BudgetLimits::MAX_CONVEX_VERTICES);
        }
    }
}

TEST(ProceduralGeometryTest, GeneratesUrbanDecalsLightsExclusionZonesAndRiverBridges)
{
    ProceduralCityParams params;
    params.widthMeters         = 400.0;
    params.depthMeters         = 400.0;
    params.blockSpanX          = 100.0;
    params.blockSpanZ          = 100.0;
    params.enableRiver         = true;
    params.riverCenterZ        = 0.0;
    params.riverHalfWidth      = 35.0;
    params.bridgeSpacingBlocks = 2;

    Network    net;
    Diagnostic err;
    ASSERT_TRUE(GenerateProceduralCityNetwork(params, net, err)) << err.Describe();

    Layout layout;
    ASSERT_TRUE(BuildRoadLayout(net, layout, err)) << err.Describe();
    AssignProceduralDistricts(params, layout);

    const auto decals = GenerateRoadMarkingDecals(layout);
    EXPECT_GT(decals.size(), 10u);

    const auto lights = GenerateStreetLightPlacements(layout);
    EXPECT_GT(lights.size(), 10u);

    BuildingLayout bl;
    for (const auto &lot : layout.lots) {
        Mass m;
        m.id           = lot.id;
        m.family       = "f";
        m.material     = "concrete";
        m.footprint    = lot.footprint;
        m.floors       = 3;
        m.height       = 10.0;
        m.groundHeight = 4.0;
        bl.buildings.push_back(std::move(m));
    }
    const auto exclusions = GenerateUrbanExclusionZones(layout, bl, 1.0);
    EXPECT_EQ(exclusions.buildingBoxes.size(), bl.buildings.size());
    EXPECT_FALSE(exclusions.roadCorridors.empty());

    ProcMesh       bridges;
    const uint32_t bridgeCount = GenerateBridgesAndViaducts(net, params, bridges);
    EXPECT_GT(bridgeCount, 0u);
    EXPECT_GT(bridges.TriangleCount(), 50u);
}
