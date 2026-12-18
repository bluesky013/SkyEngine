//
// Created on 2026/12/02.
//

#include <pcg/city/CityLayout.h>
#include <pcg/city/CityProcedural.h>

#include <algorithm>
#include <cmath>
#include <gtest/gtest.h>
#include <set>

using namespace sky::pcg::city::v2;
namespace {
    Network NetworkFixture(bool curved = false)
    {
        Network network;
        network.profile.frontage = 20;
        network.nodes            = {{"a", {0, 0}}, {"b", {70, 0}}, {"c", {140, 0}}, {"d", {0, 70}}, {"e", {70, 70}}, {"f", {140, 70}}};
        const std::array<std::array<size_t, 2>, 7> edges{{{0, 1}, {1, 2}, {3, 4}, {4, 5}, {0, 3}, {1, 4}, {2, 5}}};
        for (size_t i = 0; i < edges.size(); ++i) {
            const auto &a = network.nodes[edges[i][0]], &b = network.nodes[edges[i][1]];
            Road        road;
            road.id    = "r" + std::to_string(i);
            road.start = a.id;
            road.end   = b.id;
            sky::path::Segment segment;
            segment.control = {{{a.position[0], 0, a.position[1]},
                                {a.position[0], 0, a.position[1]},
                                {b.position[0], 0, b.position[1]},
                                {b.position[0], 0, b.position[1]}}};
            if (curved && i == 0) {
                segment.kind       = sky::path::SegmentKind::BEZIER;
                segment.control[1] = {23, 0, -6};
                segment.control[2] = {47, 0, -6};
            }
            road.path.segments.push_back(segment);
            network.roads.push_back(road);
        }
        return network;
    }
    std::set<std::string> Ids(const Layout &layout)
    {
        std::set<std::string> result;
        for (const auto &lot : layout.lots)
            result.insert(lot.id);
        return result;
    }
    Lot BuildingLot(bool corner = false)
    {
        Lot lot{"shopfront",
                "block",
                {{0, 0}, {10, 0}, {10, 12}, {0, 12}},
                {{0, 0}, {10, 0}, {10, 12}, {0, 12}},
                {{"street", 1, 0, 10, {0, 0}, {10, 0}}}};
        lot.corner = corner;
        if (corner)
            lot.fronts.push_back({"side-street", 0, 0, 12, {10, 0}, {10, 12}});
        return lot;
    }
    std::vector<Family> BuildingFamilies()
    {
        return {{"brick", "brick-wall", 3, 6, 3, 4, 3, 2}, {"stone", "stone-wall", 3, 6, 3, 4, 3, 2}};
    }
    std::vector<Module> BuildingModules()
    {
        std::vector<Module> result;
        for (const auto &family : BuildingFamilies()) {
            for (const auto role : {ModuleRole::WINDOW, ModuleRole::SHOP, ModuleRole::ENTRANCE, ModuleRole::CORNER})
                for (uint32_t i = 0; i < 2; ++i)
                    result.push_back({family.id + "-" + std::to_string(static_cast<uint32_t>(role)) + "-" + std::to_string(i), family.id, role, 3,
                                      role == ModuleRole::WINDOW ? 3. : 4., .3, double(i + 1)});
            result.push_back({family.id + "-roof", family.id, ModuleRole::ROOF, 3, .6, .3, 1});
        }
        return result;
    }
    void ExpectSameBuildings(const BuildingLayout &actual, const BuildingLayout &expected)
    {
        ASSERT_EQ(actual.buildings.size(), expected.buildings.size());
        ASSERT_EQ(actual.placements.size(), expected.placements.size());
        for (size_t i = 0; i < actual.buildings.size(); ++i) {
            const auto &a = actual.buildings[i], &b = expected.buildings[i];
            EXPECT_EQ(a.id, b.id);
            EXPECT_EQ(a.family, b.family);
            EXPECT_EQ(a.material, b.material);
            EXPECT_EQ(a.footprint, b.footprint);
            EXPECT_EQ(a.floors, b.floors);
            EXPECT_EQ(a.height, b.height);
            EXPECT_EQ(a.groundHeight, b.groundHeight);
        }
        for (size_t i = 0; i < actual.placements.size(); ++i) {
            const auto &a = actual.placements[i], &b = expected.placements[i];
            EXPECT_EQ(a.id, b.id);
            EXPECT_EQ(a.building, b.building);
            EXPECT_EQ(a.module, b.module);
            EXPECT_EQ(a.position, b.position);
            EXPECT_EQ(a.yaw, b.yaw);
        }
    }
} // namespace
TEST(CityLayout, ConvexFacesCoverFrontageWithCornerAccess)
{
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(NetworkFixture(), layout, error)) << error.Describe();
    EXPECT_EQ(layout.blocks.size(), 2);
    EXPECT_GE(layout.lots.size(), 20);
    EXPECT_LE(layout.lots.size(), 40);
    EXPECT_EQ(layout.roadSurfaces.size(), 13);
    size_t corners = 0;
    for (const auto &lot : layout.lots) {
        EXPECT_EQ(lot.footprint.size(), 4);
        EXPECT_EQ(lot.fronts.size(), lot.corner ? 2 : 1);
        corners += lot.corner;
    }
    EXPECT_EQ(corners, 8);
}
TEST(CityLayout, CurvedRoadSupportsDensityIndependentIdentity)
{
    auto       network = NetworkFixture(true);
    Layout     first, second;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, first, error)) << error.Describe();
    network.profile.sampling.maxStep = 1;
    ASSERT_TRUE(BuildRoadLayout(network, second, error)) << error.Describe();
    EXPECT_EQ(Ids(first), Ids(second));
    EXPECT_EQ(first.blocks.size(), second.blocks.size());
    std::reverse(network.roads.begin(), network.roads.end());
    std::reverse(network.nodes.begin(), network.nodes.end());
    ASSERT_TRUE(BuildRoadLayout(network, second, error)) << error.Describe();
    EXPECT_EQ(Ids(first), Ids(second));
}

TEST(CityLayout, FourWayJunctionRetainsFourBoundedFaces)
{
    Network network;
    network.profile.frontage = 30;
    for (size_t z = 0; z < 3; ++z)
        for (size_t x = 0; x < 3; ++x)
            network.nodes.push_back({std::to_string(z * 3 + x), {double(x * 70), double(z * 70)}});
    const auto connect = [&](size_t from, size_t to) {
        const auto        &a = network.nodes[from], &b = network.nodes[to];
        sky::path::Segment segment;
        segment.control = {{{a.position[0], 0, a.position[1]},
                            {a.position[0], 0, a.position[1]},
                            {b.position[0], 0, b.position[1]},
                            {b.position[0], 0, b.position[1]}}};
        Road road;
        road.id    = a.id + "-" + b.id;
        road.start = a.id;
        road.end   = b.id;
        road.path.segments.push_back(segment);
        network.roads.push_back(road);
    };
    for (size_t i = 0; i < 9; ++i) {
        if (i % 3 < 2)
            connect(i, i + 1);
        if (i < 6)
            connect(i, i + 3);
    }
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    EXPECT_EQ(layout.blocks.size(), 4u);
    EXPECT_EQ(layout.roadSurfaces.size(), 21u);
    EXPECT_EQ(layout.lots.size(), 32u);
}
TEST(CityLayout, EditingAnUnrelatedRoadIslandKeepsExistingLots)
{
    auto network = NetworkFixture(true);
    auto other   = NetworkFixture(true);
    for (auto &node : other.nodes) {
        node.id = "other-" + node.id;
        node.position[0] += 300;
    }
    for (auto &road : other.roads) {
        road.id    = "other-" + road.id;
        road.start = "other-" + road.start;
        road.end   = "other-" + road.end;
        for (auto &segment : road.path.segments)
            for (auto &point : segment.control)
                point[0] += 300;
    }
    network.nodes.insert(network.nodes.end(), other.nodes.begin(), other.nodes.end());
    network.roads.insert(network.roads.end(), other.roads.begin(), other.roads.end());
    Layout     before, after;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, before, error)) << error.Describe();
    network.roads[7].path.segments[0].control[1][2] -= 2;
    network.roads[7].path.segments[0].control[2][2] -= 2;
    ASSERT_TRUE(BuildRoadLayout(network, after, error)) << error.Describe();
    for (const auto &lot : before.lots) {
        if (lot.id.find("other-") != std::string::npos)
            continue;
        const auto found = std::find_if(after.lots.begin(), after.lots.end(), [&](const auto &candidate) { return candidate.id == lot.id; });
        ASSERT_NE(found, after.lots.end());
        EXPECT_EQ(found->polygon, lot.polygon);
        EXPECT_EQ(found->footprint, lot.footprint);
    }
}
TEST(CityLayout, RejectsCrossingNonPlanarCollapseAndKeepsOutput)
{
    auto       network = NetworkFixture();
    Layout     result;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, result, error)) << error.Describe();
    const auto expected                             = Ids(result);
    network.roads[0].path.segments[0].control[0][1] = 1;
    EXPECT_FALSE(BuildRoadLayout(network, result, error));
    EXPECT_EQ(Ids(result), expected);
    network               = NetworkFixture();
    network.profile.depth = 40;
    EXPECT_FALSE(BuildRoadLayout(network, result, error));
    EXPECT_EQ(error.stage, "blocks");
    EXPECT_EQ(Ids(result), expected);
    network                              = NetworkFixture();
    auto diagonal                        = network.roads.front();
    diagonal.id                          = "cross";
    diagonal.end                         = "f";
    diagonal.path.segments[0].control[2] = diagonal.path.segments[0].control[3] = {140, 0, 70};
    network.roads.push_back(diagonal);
    EXPECT_FALSE(BuildRoadLayout(network, result, error));
    EXPECT_EQ(error.code, "crossing");
    EXPECT_EQ(Ids(result), expected);
}
TEST(CityLayout, ThirtyTwoSeedsRetainPlanningLineage)
{
    auto       network = NetworkFixture();
    Layout     result;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, result, error)) << error.Describe();
    const auto expected = Ids(result);
    for (uint64_t seed = 0; seed < 32; ++seed) {
        network.seed = seed;
        ASSERT_TRUE(BuildRoadLayout(network, result, error)) << error.Describe();
        EXPECT_EQ(Ids(result), expected);
    }
}
TEST(CityLayout, AssemblyPreservesCollisionAndTriangleBudgets)
{
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(NetworkFixture(true), layout, error)) << error.Describe();
    Assembly assembly;
    ASSERT_TRUE(BuildAssembly(layout, {}, .15, assembly, error)) << error.Describe();
    EXPECT_LT(assembly.geometry.triangles, 614044);
    EXPECT_LE(assembly.collisions.size(), 2048);
    uint64_t triangles = 0;
    for (const auto &[key, cell] : assembly.geometry.cells)
        for (const auto &[material, primitive] : cell)
            triangles += primitive.vertices.size() / 3;
    EXPECT_EQ(triangles, assembly.geometry.triangles);
    for (const auto &body : assembly.collisions) {
        EXPECT_GE(body.points.size(), 6);
        EXPECT_LE(body.points.size(), 64);
    }
}
TEST(CityAssembly, ExteriorWallsFaceAwayFromTheConvexInterior)
{
    BuildingLayout buildings;
    buildings.buildings.push_back({"house", "stone", "wall", {{0, 0}, {10, 0}, {10, 12}, {0, 12}}, 3, 10, 4});
    Assembly   assembly;
    Diagnostic error;
    ASSERT_TRUE(BuildAssembly({}, buildings, .15, assembly, error)) << error.Describe();
    const auto &vertices = assembly.geometry.cells.at({0, 0}).at("wall").vertices;
    ASSERT_EQ(vertices.size(), 24u);
    for (const auto &v : vertices)
        EXPECT_GT((v[0] - 5) * v[3] + (v[2] - 6) * v[5], 0);
}

TEST(CityBuildings, SeedAndCatalogOrderAreStableAndDimensionsFailExplicitly)
{
    const Lot lot{
        "shopfront", "block", {{0, 0}, {10, 0}, {10, 12}, {0, 12}}, {{0, 0}, {10, 0}, {10, 12}, {0, 12}}, {{"street", 1, 0, 10, {0, 0}, {10, 0}}}};
    const std::vector<Family> families{{"stone", "warm-stone", 3, 6, 3, 4, 3, 2}};
    std::vector<Module>       modules;
    for (const auto role : {ModuleRole::WINDOW, ModuleRole::SHOP, ModuleRole::ENTRANCE})
        for (int i = 0; i < 2; ++i)
            modules.push_back({std::to_string(static_cast<uint32_t>(role)) + "-" + std::to_string(i), "stone", role, 3,
                               role == ModuleRole::WINDOW ? 3. : 4., .3, 1});
    modules.push_back({"roof", "stone", ModuleRole::ROOF, 3, .6, .3, 1});
    Diagnostic error;
    for (uint64_t seed = 0; seed < 32; ++seed) {
        BuildingLayout first, second;
        ASSERT_TRUE(BuildBuildingLayout({lot}, modules, families, seed, BuildingRuleVersion::V1, first, error)) << error.Describe();
        std::reverse(modules.begin(), modules.end());
        ASSERT_TRUE(BuildBuildingLayout({lot}, modules, families, seed, BuildingRuleVersion::V1, second, error)) << error.Describe();
        ASSERT_EQ(first.placements.size(), second.placements.size());
        for (size_t i = 0; i < first.placements.size(); ++i) {
            EXPECT_EQ(first.placements[i].id, second.placements[i].id);
            EXPECT_EQ(first.placements[i].module, second.placements[i].module);
            EXPECT_EQ(first.placements[i].position, second.placements[i].position);
        }
        EXPECT_LE(first.placements.size(), 32);
        for (auto &module : modules)
            module.width = 4;
        EXPECT_FALSE(BuildBuildingLayout({lot}, modules, families, seed, BuildingRuleVersion::V1, second, error));
        EXPECT_EQ(error.field, "catalog.dimensions");
        EXPECT_EQ(first.placements.size(), second.placements.size());
        for (auto &module : modules)
            module.width = 3;
    }
    BuildingLayout retained;
    ASSERT_TRUE(BuildBuildingLayout({lot}, modules, families, 0, BuildingRuleVersion::V1, retained, error));
    const auto count        = retained.placements.size();
    auto       incompatible = std::find_if(modules.begin(), modules.end(), [](const auto &module) { return module.role == ModuleRole::WINDOW; });
    incompatible->width     = 4;
    EXPECT_FALSE(BuildBuildingLayout({lot}, modules, families, 0, BuildingRuleVersion::V1, retained, error));
    EXPECT_EQ(error.field, "catalog.variants");
    EXPECT_EQ(retained.placements.size(), count);
    incompatible->width  = 3;
    auto wide            = lot;
    wide.footprint[1][0] = wide.footprint[2][0] = 20;
    for (uint64_t seed = 0; seed < 32; ++seed) {
        ASSERT_TRUE(BuildBuildingLayout({wide}, modules, families, seed, BuildingRuleVersion::V1, retained, error));
        std::vector<std::string> shops;
        for (const auto &placement : retained.placements)
            if (placement.module.starts_with("2-"))
                shops.push_back(placement.module);
        ASSERT_EQ(shops.size(), 5u);
        for (size_t i = 2; i < shops.size(); ++i)
            EXPECT_FALSE(shops[i] == shops[i - 1] && shops[i] == shops[i - 2]);
    }
}

TEST(CityBuildings, V1RetainsFrozenFamilyFloorAndWeightedModuleChoices)
{
    struct Expected {
        uint64_t                seed;
        const char             *family;
        uint32_t                floors;
        std::array<uint32_t, 5> variants;
    };
    const Expected expected[] = {{0, "brick", 6, {1, 0, 1, 0, 0}},
                                 {1, "stone", 3, {1, 0, 1, 1, 0}},
                                 {42, "stone", 3, {1, 1, 1, 1, 1}},
                                 {UINT64_MAX, "brick", 6, {0, 0, 0, 1, 0}}};
    for (const auto &sample : expected) {
        SCOPED_TRACE(sample.seed);
        BuildingLayout output;
        Diagnostic     error;
        ASSERT_TRUE(BuildBuildingLayout({BuildingLot()}, BuildingModules(), BuildingFamilies(), sample.seed, BuildingRuleVersion::V1, output, error))
            << error.Describe();
        ASSERT_EQ(output.buildings.size(), 1u);
        const auto &mass = output.buildings.front();
        EXPECT_EQ(mass.id, "shopfront");
        EXPECT_EQ(mass.family, sample.family);
        EXPECT_EQ(mass.floors, sample.floors);
        EXPECT_EQ(mass.height, 4 + (sample.floors - 1) * 3);
        ASSERT_EQ(output.placements.size(), sample.floors * 3 + 14);
        const std::array<std::string, 5> ids{"shopfront/facade/0/floor/0/bay/0", "shopfront/facade/0/floor/0/bay/1",
                                             "shopfront/facade/0/floor/0/bay/2", "shopfront/facade/0/floor/1/bay/0",
                                             "shopfront/facade/0/floor/" + std::to_string(sample.floors - 1) + "/bay/2"};
        const std::array<uint32_t, 5>    roles{3, 2, 2, 1, 1};
        for (size_t i = 0; i < ids.size(); ++i) {
            const auto found = std::find_if(output.placements.begin(), output.placements.end(), [&](const auto &p) { return p.id == ids[i]; });
            ASSERT_NE(found, output.placements.end());
            EXPECT_EQ(found->module, std::string(sample.family) + "-" + std::to_string(roles[i]) + "-" + std::to_string(sample.variants[i]));
        }
        const auto &entrance = output.placements.front();
        EXPECT_EQ(entrance.position, (sky::path::Point{.5, 0, 0}));
        EXPECT_EQ(entrance.yaw, 0);
    }
}

TEST(CityBuildings, UnsupportedVersionsNeverFallbackOrOverwriteLayout)
{
    BuildingLayout retained;
    Diagnostic     error;
    ASSERT_TRUE(BuildBuildingLayout({BuildingLot(true)}, BuildingModules(), BuildingFamilies(), 42, BuildingRuleVersion::V1, retained, error));
    const auto expected = retained;
    for (const auto raw : {0u, static_cast<uint32_t>(BuildingRuleVersion::END), static_cast<uint32_t>(BuildingRuleVersion::END) + 1, UINT32_MAX}) {
        EXPECT_FALSE(BuildBuildingLayout({BuildingLot(true)}, BuildingModules(), BuildingFamilies(), 1, static_cast<BuildingRuleVersion>(raw),
                                         retained, error));
        EXPECT_EQ(error.entity, "profile");
        EXPECT_EQ(error.field, "ruleVersion");
        ExpectSameBuildings(retained, expected);
    }
}

TEST(CityBuildings, FixedHierarchyKeepsEntrancesCornersFloorsAndRoofs)
{
    auto families = BuildingFamilies();
    for (auto &family : families)
        family.minFloors = family.maxFloors = 3;
    auto           modules = BuildingModules();
    BuildingLayout result;
    Diagnostic     error;
    const auto     lot = BuildingLot(true);
    ASSERT_TRUE(BuildBuildingLayout({lot}, modules, families, 42, BuildingRuleVersion::V1, result, error)) << error.Describe();
    ASSERT_EQ(result.placements.size(), 35u);
    size_t entrances = 0, corners = 0, shops = 0, windows = 0, roofs = 0;
    for (const auto &placement : result.placements) {
        const auto module = std::find_if(modules.begin(), modules.end(), [&](const auto &m) { return m.token == placement.module; });
        ASSERT_NE(module, modules.end());
        if (placement.id.find("/roof/") != std::string::npos) {
            EXPECT_EQ(module->role, ModuleRole::ROOF);
            EXPECT_EQ(placement.position[1], 10);
            ++roofs;
        } else if (placement.id.find("/floor/0/") == std::string::npos) {
            EXPECT_EQ(module->role, ModuleRole::WINDOW);
            EXPECT_TRUE(placement.position[1] == 4 || placement.position[1] == 7);
            ++windows;
        } else if (placement.id.find("/facade/0/") != std::string::npos) {
            if (placement.id.ends_with("/bay/0")) {
                EXPECT_EQ(module->role, ModuleRole::ENTRANCE);
                ++entrances;
            } else if (placement.id.ends_with("/bay/2")) {
                EXPECT_EQ(module->role, ModuleRole::CORNER);
                ++corners;
            } else {
                EXPECT_EQ(module->role, ModuleRole::SHOP);
                ++shops;
            }
        } else {
            if (placement.id.ends_with("/bay/0")) {
                EXPECT_EQ(module->role, ModuleRole::CORNER);
                ++corners;
            } else if (placement.id.ends_with("/bay/1")) {
                EXPECT_EQ(module->role, ModuleRole::ENTRANCE);
                ++entrances;
            } else {
                EXPECT_EQ(module->role, ModuleRole::SHOP);
                ++shops;
            }
        }
    }
    EXPECT_EQ(entrances, 2u);
    EXPECT_EQ(corners, 2u);
    EXPECT_EQ(shops, 3u);
    EXPECT_EQ(windows, 14u);
    EXPECT_EQ(roofs, 14u);
    auto singleBay      = lot;
    singleBay.polygon   = {{0, 0}, {3, 0}, {3, 3}, {0, 3}};
    singleBay.footprint = singleBay.polygon;
    singleBay.fronts    = {{"street", 1, 0, 3, {0, 0}, {3, 0}}, {"side-street", 0, 0, 3, {3, 0}, {3, 3}}};
    BuildingLayout narrow;
    ASSERT_TRUE(BuildBuildingLayout({singleBay}, modules, families, 42, BuildingRuleVersion::V1, narrow, error)) << error.Describe();
    ASSERT_EQ(narrow.placements.size(), 10u);
    size_t narrowEntrances = 0;
    for (const auto &placement : narrow.placements) {
        if (placement.id.find("/floor/0/") == std::string::npos)
            continue;
        const auto module = std::find_if(modules.begin(), modules.end(), [&](const auto &m) { return m.token == placement.module; });
        ASSERT_NE(module, modules.end());
        EXPECT_EQ(module->role, ModuleRole::ENTRANCE);
        EXPECT_TRUE(placement.id.ends_with("/bay/0"));
        ++narrowEntrances;
    }
    EXPECT_EQ(narrowEntrances, 2u);
    const auto expected = result;
    for (const auto required : {ModuleRole::ENTRANCE, ModuleRole::CORNER}) {
        auto missing = modules;
        std::erase_if(missing, [&](const auto &m) { return m.role == required; });
        EXPECT_FALSE(BuildBuildingLayout({lot}, missing, families, 42, BuildingRuleVersion::V1, result, error));
        EXPECT_EQ(error.field, "catalog");
        ExpectSameBuildings(result, expected);
    }
    auto other = lot;
    other.id   = "unrelated";
    BuildingLayout before, reordered;
    ASSERT_TRUE(BuildBuildingLayout({lot, other}, modules, families, 42, BuildingRuleVersion::V1, before, error));
    std::reverse(modules.begin(), modules.end());
    std::reverse(families.begin(), families.end());
    ASSERT_TRUE(BuildBuildingLayout({other, lot}, modules, families, 42, BuildingRuleVersion::V1, reordered, error));
    ExpectSameBuildings(before, reordered);
    std::erase_if(reordered.buildings, [](const auto &mass) { return mass.id != "shopfront"; });
    std::erase_if(reordered.placements, [](const auto &placement) { return placement.building != "shopfront"; });
    ExpectSameBuildings(reordered, expected);
}

TEST(CityBuildings, CornerLotWithPrimaryOneUsesSecondaryEdgeThreeAndSharedCornerVertex)
{
    auto families = BuildingFamilies();
    for (auto &family : families)
        family.minFloors = family.maxFloors = 3;
    const auto modules = BuildingModules();
    Lot        lot     = BuildingLot(true);
    // fronts[0] enters v0 along edge 3 (v3->v0), fronts[1] (primary=1) leaves v0 along edge 0 (v0->v1).
    lot.fronts  = {{"side-street", 0, 0, 12, {0, 12}, {0, 0}}, {"main-street", 1, 0, 10, {0, 0}, {10, 0}}};
    lot.primary = 1;
    BuildingLayout result;
    Diagnostic     error;
    ASSERT_TRUE(BuildBuildingLayout({lot}, modules, families, 42, BuildingRuleVersion::V1, result, error)) << error.Describe();
    const auto findPlacement = [&](const std::string &suffix) -> const Placement * {
        const auto it = std::find_if(result.placements.begin(), result.placements.end(),
                                     [&](const auto &p) { return p.id.ends_with(suffix); });
        return it == result.placements.end() ? nullptr : &*it;
    };
    const auto roleOf = [&](const Placement *p) {
        const auto it = std::find_if(modules.begin(), modules.end(), [&](const auto &m) { return m.token == p->module; });
        return it == modules.end() ? ModuleRole::END : it->role;
    };
    const auto *f0Corner   = findPlacement("/facade/0/floor/0/bay/0");
    const auto *f0Entrance = findPlacement("/facade/0/floor/0/bay/1");
    const auto *f1Entrance = findPlacement("/facade/1/floor/0/bay/0");
    const auto *f1Corner   = findPlacement("/facade/1/floor/0/bay/3");
    ASSERT_NE(f0Corner, nullptr);
    ASSERT_NE(f0Entrance, nullptr);
    ASSERT_NE(f1Entrance, nullptr);
    ASSERT_NE(f1Corner, nullptr);
    EXPECT_EQ(roleOf(f0Corner), ModuleRole::CORNER);
    EXPECT_EQ(roleOf(f0Entrance), ModuleRole::ENTRANCE);
    EXPECT_EQ(roleOf(f1Entrance), ModuleRole::ENTRANCE);
    EXPECT_EQ(roleOf(f1Corner), ModuleRole::CORNER);
    // Secondary facade must sit on edge 3 (x == 0, facing -X), not on neighbor wall edge 1 (x == 10).
    EXPECT_NEAR(f1Entrance->position[0], 0.0, 1e-6);
    EXPECT_NEAR(f1Corner->position[0], 0.0, 1e-6);
    EXPECT_LT(f1Corner->position[2], f1Entrance->position[2]);
}

TEST(CityLayout, NonConvexAndCurvedLotFootprintsRespectPolygonAndSetback)
{
    const auto network = NetworkFixture(true);
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    const auto pointSegmentDistance = [](Point2 p, Point2 a, Point2 b) {
        const double abx = b[0] - a[0], aby = b[1] - a[1];
        const double dd  = abx * abx + aby * aby;
        const double t   = dd > 1e-18 ? std::clamp(((p[0] - a[0]) * abx + (p[1] - a[1]) * aby) / dd, 0.0, 1.0) : 0.0;
        return std::hypot(p[0] - (a[0] + abx * t), p[1] - (a[1] + aby * t));
    };
    const sky::geometry::PlanarLimits limits{};
    for (const auto &lot : layout.lots) {
        ASSERT_EQ(lot.footprint.size(), 4u) << lot.id;
        std::string why;
        ASSERT_TRUE(sky::geometry::ValidateRing(lot.footprint, limits, true, why)) << lot.id << ": " << why;
        for (const auto &c : lot.footprint) {
            bool inside = false;
            ASSERT_TRUE(sky::geometry::Contains(lot.polygon, c, limits, inside, why)) << lot.id;
            EXPECT_TRUE(inside) << lot.id;
        }
        for (size_t i = 0; i < lot.footprint.size(); ++i) {
            const auto &c0 = lot.footprint[i], &c1 = lot.footprint[(i + 1) % lot.footprint.size()];
            for (size_t j = 0; j < lot.polygon.size(); ++j) {
                const auto &p0 = lot.polygon[j], &p1 = lot.polygon[(j + 1) % lot.polygon.size()];
                bool        hit = false;
                ASSERT_TRUE(sky::geometry::SegmentsIntersect(c0, c1, p0, p1, limits, hit, why)) << lot.id;
                EXPECT_FALSE(hit) << lot.id;
                EXPECT_GE(pointSegmentDistance(c0, p0, p1), network.profile.setback - 0.003) << lot.id;
                EXPECT_GE(pointSegmentDistance(p0, c0, c1), network.profile.setback - 0.003) << lot.id;
            }
        }
    }
}

TEST(CityLayout, RejectsParallelRoadsBetweenSameNodes)
{
    auto network = NetworkFixture(true);
    auto parallel = network.roads.front();
    parallel.id   = "r0-parallel";
    parallel.path.segments[0].control[1] = {23, 0, -14};
    parallel.path.segments[0].control[2] = {47, 0, -14};
    network.roads.push_back(parallel);
    Layout     layout;
    Diagnostic error;
    EXPECT_FALSE(BuildRoadLayout(network, layout, error));
    EXPECT_EQ(error.code, "edge");
}

TEST(CityAssembly, ConsolidatesConvexCollisionsAndUsesConfiguredSurfaceMaterials)
{
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(NetworkFixture(true), layout, error)) << error.Describe();
    Assembly         assembly;
    SurfaceMaterials materials{"custom-asphalt", "custom-paving", "custom-curb", "custom-grass", "custom-roof"};
    ASSERT_TRUE(BuildAssembly(layout, {}, .15, assembly, error, materials)) << error.Describe();
    EXPECT_LT(assembly.collisions.size(), 300u);
    const auto &cell = assembly.geometry.cells.at({0, 0});
    EXPECT_TRUE(cell.contains("custom-asphalt"));
    EXPECT_TRUE(cell.contains("custom-paving"));
    EXPECT_TRUE(cell.contains("custom-curb"));
    EXPECT_TRUE(cell.contains("custom-grass"));
    EXPECT_FALSE(cell.contains("asphalt"));
}
TEST(CityLayout, StraightBlockLotsProduceOrthogonalRectangularFootprints)
{
    auto network             = NetworkFixture(false);
    network.profile.frontage = 14;
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    ASSERT_EQ(layout.blocks.size(), 2u);
    for (const auto &block : layout.blocks) {
        EXPECT_EQ(block.curb.size(), 4u) << block.id;
        EXPECT_EQ(block.buildable.size(), 4u) << block.id;
        EXPECT_EQ(block.courtyard.size(), 4u) << block.id;
        EXPECT_EQ(block.sidewalks.size(), 4u) << block.id;
    }
    for (const auto &lot : layout.lots) {
        ASSERT_EQ(lot.footprint.size(), 4u) << lot.id;
        for (size_t i = 0; i < 4; ++i) {
            const auto &a  = lot.footprint[i];
            const auto &b  = lot.footprint[(i + 1) & 3];
            const auto &c  = lot.footprint[(i + 2) & 3];
            const double ux = b[0] - a[0], uy = b[1] - a[1], vx = c[0] - b[0], vy = c[1] - b[1];
            const double cosAngle = std::abs((ux * vx + uy * vy) / (std::hypot(ux, uy) * std::hypot(vx, vy)));
            EXPECT_LT(cosAngle, 1e-3) << lot.id << " edge " << i;
        }
    }
}
TEST(CityLayout, CurvedJunctionRoadAndCurbShareExactVerticesWithZeroGap)
{
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(NetworkFixture(true), layout, error)) << error.Describe();
    const auto jA = std::find_if(layout.roadSurfaces.begin(), layout.roadSurfaces.end(), [](const auto &s) { return s.id == "junction/a"; });
    const auto r0 = std::find_if(layout.roadSurfaces.begin(), layout.roadSurfaces.end(), [](const auto &s) { return s.id == "road/r0"; });
    const auto b0 = std::find_if(layout.blocks.begin(), layout.blocks.end(), [](const auto &b) { return b.id == "block/r0/r2/r4/r5"; });
    ASSERT_NE(jA, layout.roadSurfaces.end());
    ASSERT_NE(r0, layout.roadSurfaces.end());
    ASSERT_NE(b0, layout.blocks.end());
    ASSERT_GE(r0->slices.size(), 4u);
    const auto hasPoint = [](const Ring &ring, Point2 target) {
        return std::any_of(ring.begin(), ring.end(), [&](const Point2 &p) { return std::hypot(p[0] - target[0], p[1] - target[1]) < 1e-9; });
    };
    // Corner between r0 and r4 at node a must be shared identically between junction/a and block.curb.
    const auto cornerIt = std::find_if(b0->curb.begin(), b0->curb.end(), [](const Point2 &p) { return std::abs(p[0] - 4.0) < 1e-6 && p[1] < 10.0; });
    ASSERT_NE(cornerIt, b0->curb.end());
    EXPECT_TRUE(hasPoint(jA->polygon, *cornerIt));
    // Road strip r0 left vertices must match both junction/a port and block.curb exactly.
    EXPECT_TRUE(hasPoint(jA->polygon, r0->slices.front().left));
    EXPECT_TRUE(hasPoint(b0->curb, r0->slices.front().left));
    EXPECT_TRUE(hasPoint(b0->curb, r0->slices.back().left));
}
TEST(CityLayout, RejectsTightCurvatureExceedingRoadAndSidewalkWidth)
{
    auto network = NetworkFixture(true);
    // Tight curve with midpoint curvature radius ~3.4 m, well below width/2 + sidewalk = 7 m.
    network.roads[0].path.segments[0].control[1] = {55, 0, -25};
    network.roads[0].path.segments[0].control[2] = {15, 0, -25};
    Layout     layout;
    Diagnostic error;
    EXPECT_FALSE(BuildRoadLayout(network, layout, error));
    EXPECT_EQ(error.code, "curvature");
}
TEST(CityLayout, HandlesReflexJunctionSectorsWithoutSpikes)
{
    Network network;
    network.profile.frontage = 16;
    // Pentagon with a 170-degree 2-way bend on top and a 3-way node with a 210-degree reflex exterior sector.
    network.nodes = {{"a", {0, 0}}, {"m", {40, -3.5}}, {"b", {80, 0}}, {"c", {80, 70}}, {"d", {0, 70}}};
    const std::array<std::array<size_t, 2>, 5> edges{{{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 0}}};
    for (size_t i = 0; i < edges.size(); ++i) {
        const auto &a = network.nodes[edges[i][0]], &b = network.nodes[edges[i][1]];
        Road        road;
        road.id    = "e" + std::to_string(i);
        road.start = a.id;
        road.end   = b.id;
        road.path.segments.push_back({sky::path::SegmentKind::LINEAR,
                                      {{{a.position[0], 0, a.position[1]},
                                        {a.position[0], 0, a.position[1]},
                                        {b.position[0], 0, b.position[1]},
                                        {b.position[0], 0, b.position[1]}}}});
        network.roads.push_back(road);
    }
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    const auto jM = std::find_if(layout.roadSurfaces.begin(), layout.roadSurfaces.end(), [](const auto &s) { return s.id == "junction/m"; });
    ASSERT_NE(jM, layout.roadSurfaces.end());
    for (const auto &p : jM->polygon)
        EXPECT_LT(std::hypot(p[0] - 40.0, p[1] + 3.5), 10.0);
}
TEST(CityAssembly, EmitsPathAlignedRoadSidewalkAndWallUVs)
{
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(NetworkFixture(true), layout, error)) << error.Describe();
    Assembly assembly;
    ASSERT_TRUE(BuildAssembly(layout, {}, .15, assembly, error)) << error.Describe();
    const auto &asphalt = assembly.geometry.cells.at({0, 0}).at("asphalt");
    const auto &r0Spans = asphalt.entities.at("road/r0");
    ASSERT_FALSE(r0Spans.empty());
    double minU = 1e9, maxU = -1e9, minV = 1e9, maxV = -1e9;
    for (const auto &span : r0Spans)
        for (uint32_t i = span[0]; i < span[0] + span[1]; ++i) {
            minU = std::min(minU, asphalt.vertices[i][6]);
            maxU = std::max(maxU, asphalt.vertices[i][6]);
            minV = std::min(minV, asphalt.vertices[i][7]);
            maxV = std::max(maxV, asphalt.vertices[i][7]);
        }
    EXPECT_NEAR(minU, 0.0, 1e-4);
    EXPECT_NEAR(maxU, 2.0, 1e-3);
    EXPECT_GT(maxV - minV, 14.0);

    // A 45-degree rotated 10x10 building wall must span 10/4 = 2.5 UV units horizontally without sqrt(2) distortion.
    const double   s = 10.0 / std::sqrt(2.0);
    BuildingLayout rotated;
    rotated.buildings.push_back({"diag", "stone", "wall", {{0, 0}, {s, s}, {0, 2 * s}, {-s, s}}, 3, 10, 4});
    Assembly wallAsm;
    ASSERT_TRUE(BuildAssembly({}, rotated, .15, wallAsm, error)) << error.Describe();
    const auto &wallVerts = wallAsm.geometry.cells.at({0, 0}).at("wall").vertices;
    ASSERT_EQ(wallVerts.size(), 24u);
    double wallMaxU = 0;
    for (const auto &v : wallVerts)
        wallMaxU = std::max(wallMaxU, v[6]);
    EXPECT_NEAR(wallMaxU, 2.5, 1e-4);
}
TEST(CityLayout, SupportsInwardCurvedAndSCurvedConcaveBlocks)
{
    const sky::geometry::PlanarLimits limits{};
    const auto                        pointSegDist = [](Point2 p, Point2 a, Point2 b) {
        const double abx = b[0] - a[0], aby = b[1] - a[1], dd = abx * abx + aby * aby;
        const double t = dd > 1e-18 ? std::clamp(((p[0] - a[0]) * abx + (p[1] - a[1]) * aby) / dd, 0.0, 1.0) : 0.0;
        return std::hypot(p[0] - (a[0] + abx * t), p[1] - (a[1] + aby * t));
    };
    for (const bool sCurve : {false, true}) {
        SCOPED_TRACE(sCurve ? "S-curve" : "inward-curve");
        auto network = NetworkFixture(true);
        if (sCurve) {
            network.roads[0].path.segments[0].control[1] = {23, 0, -5};
            network.roads[0].path.segments[0].control[2] = {47, 0, 5};
        } else {
            network.roads[0].path.segments[0].control[1] = {23, 0, 6};
            network.roads[0].path.segments[0].control[2] = {47, 0, 6};
        }
        Layout     layout;
        Diagnostic error;
        ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
        ASSERT_EQ(layout.blocks.size(), 2u);
        std::string convexWhy;
        const auto  b0 = std::find_if(layout.blocks.begin(), layout.blocks.end(), [](const auto &b) { return b.id == "block/r0/r2/r4/r5"; });
        ASSERT_NE(b0, layout.blocks.end());
        EXPECT_FALSE(sky::geometry::ValidateRing(b0->curb, limits, true, convexWhy));
        EXPECT_TRUE(sky::geometry::ValidateRing(b0->curb, limits, false, convexWhy)) << convexWhy;
        EXPECT_TRUE(sky::geometry::ValidateRing(b0->buildable, limits, false, convexWhy)) << convexWhy;
        EXPECT_TRUE(sky::geometry::ValidateRing(b0->courtyard, limits, false, convexWhy)) << convexWhy;
        for (const auto &lot : layout.lots) {
            ASSERT_EQ(lot.footprint.size(), 4u) << lot.id;
            for (const auto &c : lot.footprint) {
                bool        inside = false;
                std::string why;
                ASSERT_TRUE(sky::geometry::Contains(lot.polygon, c, limits, inside, why)) << lot.id;
                EXPECT_TRUE(inside) << lot.id;
                for (size_t j = 0; j < lot.polygon.size(); ++j)
                    EXPECT_GE(pointSegDist(c, lot.polygon[j], lot.polygon[(j + 1) % lot.polygon.size()]), network.profile.setback - 0.003) << lot.id;
            }
        }
        Assembly assembly;
        ASSERT_TRUE(BuildAssembly(layout, {}, .15, assembly, error)) << error.Describe();
        EXPECT_GT(assembly.geometry.triangles, 0u);
        EXPECT_LE(assembly.collisions.size(), 2048u);
    }
}
TEST(CityLayout, SupportsLShapedConcaveBlockWithReflexInnerCorner)
{
    Network network;
    network.profile.frontage = 16;
    network.nodes            = {{"a", {0, 0}}, {"b", {120, 0}}, {"c", {120, 60}}, {"d", {60, 60}}, {"e", {60, 120}}, {"f", {0, 120}}};
    const std::array<std::array<size_t, 2>, 6> edges{{{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 0}}};
    for (size_t i = 0; i < edges.size(); ++i) {
        const auto &a = network.nodes[edges[i][0]], &b = network.nodes[edges[i][1]];
        Road        road;
        road.id    = "r" + std::to_string(i);
        road.start = a.id;
        road.end   = b.id;
        road.path.segments.push_back({sky::path::SegmentKind::LINEAR,
                                      {{{a.position[0], 0, a.position[1]},
                                        {a.position[0], 0, a.position[1]},
                                        {b.position[0], 0, b.position[1]},
                                        {b.position[0], 0, b.position[1]}}}});
        network.roads.push_back(road);
    }
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    ASSERT_EQ(layout.blocks.size(), 1u);
    const auto &block = layout.blocks.front();
    EXPECT_EQ(block.curb.size(), 6u);
    EXPECT_EQ(block.buildable.size(), 6u);
    EXPECT_EQ(block.courtyard.size(), 6u);
    const auto hasPt = [](const Ring &ring, Point2 target) {
        return std::any_of(ring.begin(), ring.end(), [&](const Point2 &p) { return std::hypot(p[0] - target[0], p[1] - target[1]) < 1e-6; });
    };
    EXPECT_TRUE(hasPt(block.curb, {56, 56}));
    EXPECT_TRUE(hasPt(block.buildable, {53, 53}));
    EXPECT_TRUE(hasPt(block.courtyard, {39, 39}));

    const auto reflexCorner = std::find_if(layout.lots.begin(), layout.lots.end(), [](const auto &l) { return l.id.ends_with("/corner/r2/r3"); });
    ASSERT_NE(reflexCorner, layout.lots.end());
    EXPECT_EQ(reflexCorner->polygon.size(), 6u);
    ASSERT_EQ(reflexCorner->footprint.size(), 4u);
    // Primary facade (edge 0 -> r2 along z=53) must sit at exact 1 m setback (z=52), facing the inner street.
    EXPECT_NEAR(reflexCorner->footprint[0][1], 52.0, 1e-3);
    EXPECT_NEAR(reflexCorner->footprint[1][1], 52.0, 1e-3);

    std::vector<Lot> selected{*reflexCorner};
    for (const auto &lot : layout.lots)
        if (lot.id != reflexCorner->id && selected.size() < 8)
            selected.push_back(lot);
    BuildingLayout buildings;
    ASSERT_TRUE(BuildBuildingLayout(selected, BuildingModules(), BuildingFamilies(), 7, BuildingRuleVersion::V1, buildings, error))
        << error.Describe();
    Assembly assembly;
    ASSERT_TRUE(BuildAssembly(layout, buildings, .15, assembly, error)) << error.Describe();
    EXPECT_GT(assembly.geometry.triangles, 0u);
    EXPECT_LE(assembly.collisions.size(), 2048u);
}
TEST(CityLayout, OBBRecursiveSubdivisionHandlesNarrowTriangularAndLShapedBlocks)
{
    const auto makeLinearNetwork = [](std::vector<Node> nodes, std::vector<std::array<size_t, 2>> edges) {
        Network net;
        net.profile.subdivision = SubdivisionMode::OBB_RECURSIVE;
        net.profile.frontage    = 14;
        net.profile.depth       = 14;
        net.nodes               = std::move(nodes);
        for (size_t i = 0; i < edges.size(); ++i) {
            const auto &a = net.nodes[edges[i][0]], &b = net.nodes[edges[i][1]];
            Road        road;
            road.id    = "r" + std::to_string(i);
            road.start = a.id;
            road.end   = b.id;
            road.path.segments.push_back({sky::path::SegmentKind::LINEAR,
                                          {{{a.position[0], 0, a.position[1]},
                                            {a.position[0], 0, a.position[1]},
                                            {b.position[0], 0, b.position[1]},
                                            {b.position[0], 0, b.position[1]}}}});
            net.roads.push_back(road);
        }
        return net;
    };
    // 1. Narrow 36x70 block where buildable width (22 m) < 2*depth (28 m), plus 2. triangular block, plus 3. L-block.
    const std::vector<std::pair<const char *, Network>> cases{
        {"narrow", makeLinearNetwork({{"a", {0, 0}}, {"b", {36, 0}}, {"c", {36, 70}}, {"d", {0, 70}}}, {{0, 1}, {1, 2}, {2, 3}, {3, 0}})},
        {"triangle", makeLinearNetwork({{"a", {0, 0}}, {"b", {90, 0}}, {"c", {45, 80}}}, {{0, 1}, {1, 2}, {2, 0}})},
        {"l-block",
         makeLinearNetwork({{"a", {0, 0}}, {"b", {100, 0}}, {"c", {100, 50}}, {"d", {50, 50}}, {"e", {50, 100}}, {"f", {0, 100}}},
                           {{0, 1}, {1, 2}, {2, 3}, {3, 4}, {4, 5}, {5, 0}})}};
    for (const auto &[label, baseNet] : cases) {
        SCOPED_TRACE(label);
        Layout     layout;
        Diagnostic error;
        ASSERT_TRUE(BuildRoadLayout(baseNet, layout, error)) << error.Describe();
        ASSERT_EQ(layout.blocks.size(), 1u);
        EXPECT_TRUE(layout.blocks.front().courtyard.empty());
        ASSERT_GE(layout.lots.size(), 2u);
        double lotArea = 0;
        for (const auto &lot : layout.lots) {
            EXPECT_FALSE(lot.fronts.empty()) << lot.id;
            EXPECT_EQ(lot.footprint.size(), 4u) << lot.id;
            lotArea += sky::geometry::SignedArea(lot.polygon);
        }
        EXPECT_NEAR(lotArea, sky::geometry::SignedArea(layout.blocks.front().buildable), 0.5);

        // Input order independence of OBB lot identities.
        auto reordered = baseNet;
        std::reverse(reordered.nodes.begin(), reordered.nodes.end());
        std::reverse(reordered.roads.begin(), reordered.roads.end());
        Layout second;
        ASSERT_TRUE(BuildRoadLayout(reordered, second, error)) << error.Describe();
        EXPECT_EQ(Ids(layout), Ids(second));

        std::vector<Lot> subset(layout.lots.begin(), layout.lots.begin() + static_cast<ptrdiff_t>(std::min<size_t>(6, layout.lots.size())));
        BuildingLayout   buildings;
        ASSERT_TRUE(BuildBuildingLayout(subset, BuildingModules(), BuildingFamilies(), 11, BuildingRuleVersion::V1, buildings, error))
            << error.Describe();
        Assembly assembly;
        ASSERT_TRUE(BuildAssembly(layout, buildings, .15, assembly, error)) << error.Describe();
        EXPECT_GT(assembly.geometry.triangles, 0u);
    }
}
TEST(CityLayout, RejectsInvalidSubdivisionModeEnumWithoutOverwritingOutput)
{
    auto       network = NetworkFixture();
    Layout     retained;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, retained, error)) << error.Describe();
    const auto expectedIds = Ids(retained);
    for (const auto raw : {static_cast<uint8_t>(SubdivisionMode::END), static_cast<uint8_t>(255)}) {
        network.profile.subdivision = static_cast<SubdivisionMode>(raw);
        EXPECT_FALSE(BuildRoadLayout(network, retained, error));
        EXPECT_EQ(error.field, "subdivision");
        EXPECT_EQ(Ids(retained), expectedIds);
    }
}
TEST(CityLayout, DenseRoadGridScaleCheckRemainsValidAndFast)
{
    Network network;
    network.profile.frontage = 24;
    for (size_t z = 0; z < 4; ++z)
        for (size_t x = 0; x < 4; ++x)
            network.nodes.push_back({"n" + std::to_string(z * 4 + x), {double(x * 70), double(z * 70)}});
    const auto connect = [&](size_t from, size_t to) {
        const auto &a = network.nodes[from], &b = network.nodes[to];
        Road        road;
        road.id    = a.id + "_" + b.id;
        road.start = a.id;
        road.end   = b.id;
        road.path.segments.push_back({sky::path::SegmentKind::LINEAR,
                                      {{{a.position[0], 0, a.position[1]},
                                        {a.position[0], 0, a.position[1]},
                                        {b.position[0], 0, b.position[1]},
                                        {b.position[0], 0, b.position[1]}}}});
        network.roads.push_back(road);
    };
    for (size_t i = 0; i < 16; ++i) {
        if (i % 4 < 3)
            connect(i, i + 1);
        if (i < 12)
            connect(i, i + 4);
    }
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    EXPECT_EQ(layout.blocks.size(), 9u);
    EXPECT_EQ(layout.roadSurfaces.size(), 40u);
    EXPECT_EQ(layout.lots.size(), 108u);
    Assembly assembly;
    ASSERT_TRUE(BuildAssembly(layout, {}, .15, assembly, error)) << error.Describe();
    EXPECT_LE(assembly.collisions.size(), 2048u);
}
TEST(CityLayout, SupportsGraded3DRoadsSlopedSidewalksAndPlinthBuildings)
{
    auto network             = NetworkFixture(true);
    network.profile.maxGrade = 0.12;
    const auto elevOf        = [](const std::string &id) {
        if (id == "a" || id == "d")
            return 0.0;
        if (id == "b" || id == "e")
            return 4.0;
        return 8.0;
    };
    for (auto &node : network.nodes)
        node.elevation = elevOf(node.id);
    for (auto &road : network.roads) {
        const double y0 = elevOf(road.start), y1 = elevOf(road.end);
        auto        &c = road.path.segments[0].control;
        c[0][1]        = y0;
        c[1][1]        = y0 + (y1 - y0) / 3.0;
        c[2][1]        = y0 + (y1 - y0) * 2.0 / 3.0;
        c[3][1]        = y1;
    }
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    ASSERT_EQ(layout.blocks.size(), 2u);

    // Road r0 slices must climb smoothly from 0 m to 4 m and match junction/a port elevation exactly.
    const auto jA = std::find_if(layout.roadSurfaces.begin(), layout.roadSurfaces.end(), [](const auto &s) { return s.id == "junction/a"; });
    const auto r0 = std::find_if(layout.roadSurfaces.begin(), layout.roadSurfaces.end(), [](const auto &s) { return s.id == "road/r0"; });
    ASSERT_NE(jA, layout.roadSurfaces.end());
    ASSERT_NE(r0, layout.roadSurfaces.end());
    ASSERT_EQ(jA->vertexElevations.size(), jA->polygon.size());
    ASSERT_GE(r0->slices.size(), 4u);
    EXPECT_GT(r0->slices.back().elevation, r0->slices.front().elevation + 3.0);
    for (size_t i = 0; i < jA->polygon.size(); ++i)
        if (std::hypot(jA->polygon[i][0] - r0->slices.front().left[0], jA->polygon[i][1] - r0->slices.front().left[1]) < 1e-6)
            EXPECT_NEAR(jA->vertexElevations[i], r0->slices.front().elevation, 1e-6);

    bool anyPlinth = false;
    for (const auto &lot : layout.lots) {
        EXPECT_GT(lot.baseElevation, 0.0);
        if (lot.foundationDepth > 0.31)
            anyPlinth = true;
    }
    EXPECT_TRUE(anyPlinth);

    std::vector<Lot> subset(layout.lots.begin(), layout.lots.begin() + 6);
    BuildingLayout   buildings;
    ASSERT_TRUE(BuildBuildingLayout(subset, BuildingModules(), BuildingFamilies(), 5, BuildingRuleVersion::V1, buildings, error))
        << error.Describe();
    Assembly assembly;
    ASSERT_TRUE(BuildAssembly(layout, buildings, .15, assembly, error)) << error.Describe();
    EXPECT_GT(assembly.geometry.triangles, 0u);
    EXPECT_LE(assembly.collisions.size(), 2048u);

    // Exceeding maxGrade (5.7% actual vs 4% limit) or mismatched endpoint elevation must fail without overwriting layout.
    const auto savedIds      = Ids(layout);
    network.profile.maxGrade = 0.04;
    EXPECT_FALSE(BuildRoadLayout(network, layout, error));
    EXPECT_EQ(error.code, "grade");
    EXPECT_EQ(Ids(layout), savedIds);

    network.profile.maxGrade                     = 0.12;
    network.roads[0].path.segments[0].control[0][1] = 1.0;
    EXPECT_FALSE(BuildRoadLayout(network, layout, error));
    EXPECT_EQ(error.code, "endpoint");
    EXPECT_EQ(Ids(layout), savedIds);
}

TEST(CityProcedural, GeneratesValidMultiTierCityWithRiverHillsDistrictsAndFurniture)
{
    ProceduralCityParams params;
    params.widthMeters         = 720.0;
    params.depthMeters         = 720.0;
    params.blockSpanX          = 120.0;
    params.blockSpanZ          = 120.0;
    params.arterialEvery       = 3;
    params.collectorEvery      = 2;
    params.organicJitter       = 0.05;
    params.curveOffset         = 0.0;
    params.elevationAmplitude  = 8.0;
    params.enableRiver         = true;
    params.bridgeSpacingBlocks = 2;
    params.seed                = 1337;
    params.profile.frontage    = 20.0;
    params.profile.depth       = 18.0;
    params.profile.maxGrade    = 0.10;
    params.profile.maxParcels  = 0;

    Network    network;
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(GenerateProceduralCityNetwork(params, network, error)) << error.Describe();
    EXPECT_GT(network.nodes.size(), 30u);
    EXPECT_GT(network.roads.size(), 50u);
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    AssignProceduralDistricts(params, layout);

    bool hasCbd = false, hasWaterfront = false, hasOther = false;
    for (const auto &block : layout.blocks) {
        if (block.district == DistrictKind::CBD)
            hasCbd = true;
        else if (block.district == DistrictKind::WATERFRONT)
            hasWaterfront = true;
        else
            hasOther = true;
    }
    EXPECT_TRUE(hasCbd);
    EXPECT_TRUE(hasWaterfront);
    EXPECT_TRUE(hasOther);

    StreetFurnitureConfig sf;
    sf.lampToken     = "lamp";
    sf.treeToken     = "tree";
    sf.parkTreeToken = "park-tree";
    std::vector<Placement> furniture;
    ASSERT_TRUE(BuildStreetFurniture(layout, sf, params.seed, furniture, error)) << error.Describe();
    EXPECT_GT(furniture.size(), 50u);
}

TEST(CityBuildings, V2SupportsDistrictMatchedTowersRoofsFourSidedFacadesAndSpatialCells)
{
    ProceduralCityParams params;
    params.widthMeters        = 600.0;
    params.depthMeters        = 600.0;
    params.blockSpanX         = 120.0;
    params.blockSpanZ         = 120.0;
    params.seed               = 99;
    params.profile.frontage   = 24.0;
    params.profile.depth      = 18.0;
    params.profile.maxParcels = 0;

    Network    network;
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(GenerateProceduralCityNetwork(params, network, error)) << error.Describe();
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    AssignProceduralDistricts(params, layout);

    std::vector<Family> families = {
        {"cbd_tower", "glass", 20, 36, 3.5, 5.0, 3.0, 2.0, DistrictKind::CBD, RoofStyle::PARAPET, true, 4, 0.2, 1.2},
        {"res_gable", "brick", 3, 6, 3.0, 3.5, 3.0, 2.0, DistrictKind::RESIDENTIAL, RoofStyle::GABLED, false, 2, 0.2, 0.0},
        {"mid_step", "stone", 5, 10, 3.2, 4.2, 3.0, 2.0, DistrictKind::END, RoofStyle::STEPPED, false, 2, 0.2, 0.0},
    };
    BuildingLayout buildings;
    ASSERT_TRUE(BuildBuildingLayout(layout.lots, {}, families, params.seed, BuildingRuleVersion::V2, buildings, error)) << error.Describe();
    EXPECT_EQ(buildings.buildings.size(), layout.lots.size());
    bool hasTallTower = false, hasTiers = false, hasGabled = false;
    for (const auto &b : buildings.buildings) {
        if (b.floors > 16)
            hasTallTower = true;
        if (!b.tiers.empty())
            hasTiers = true;
        if (b.roofStyle == RoofStyle::GABLED)
            hasGabled = true;
    }
    EXPECT_TRUE(hasTallTower);
    EXPECT_TRUE(hasTiers);
    EXPECT_TRUE(hasGabled);

    Assembly        assembly;
    AssemblyOptions opts;
    opts.cellSize      = 256.0;
    opts.recenterCells = true;
    ASSERT_TRUE(BuildAssembly(layout, buildings, 0.15, assembly, error, {}, opts)) << error.Describe();
    EXPECT_GT(assembly.geometry.cells.size(), 4u);
    EXPECT_EQ(assembly.geometry.cellOrigins.size(), assembly.geometry.cells.size());
    EXPECT_GT(assembly.geometry.triangles, 1000u);
}

TEST(CityProcedural, ScalesBeyondLegacy128NodeAnd256RoadCeilings)
{
    ProceduralCityParams params;
    params.widthMeters        = 1600.0;
    params.depthMeters        = 1600.0;
    params.blockSpanX         = 140.0;
    params.blockSpanZ         = 140.0;
    params.seed               = 7;
    params.profile.frontage   = 28.0;
    params.profile.depth      = 18.0;
    params.profile.maxParcels = 0;

    Network    network;
    Layout     layout;
    Diagnostic error;
    ASSERT_TRUE(GenerateProceduralCityNetwork(params, network, error)) << error.Describe();
    EXPECT_GT(network.nodes.size(), 128u);
    EXPECT_GT(network.roads.size(), 256u);
    ASSERT_TRUE(BuildRoadLayout(network, layout, error)) << error.Describe();
    EXPECT_GT(layout.blocks.size(), 100u);
    EXPECT_GT(layout.lots.size(), 512u);
}
