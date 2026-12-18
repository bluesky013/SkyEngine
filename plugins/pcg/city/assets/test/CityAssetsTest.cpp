//
// Created on 2026/12/02.
//

#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <pcg/city/assets/CityAssets.h>
#include <pcg/city/assets/CityLayoutAssets.h>
#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

TEST(CityAssetsTest, UniqueMetadataOwnerRegistersAuthoringTypes)
{
    auto *context = sky::SerializationContext::Get();
    EXPECT_NE(context->FindType("PCG.City.CityBuildDocument"), nullptr);
    EXPECT_NE(context->FindType("PCG.City.V2.RecipeSource"), nullptr);
    EXPECT_NE(context->FindType("PCG.City.V2.ProfileSource"), nullptr);
    EXPECT_NE(context->FindType("PCG.City.V2.PlanningSource"), nullptr);
    EXPECT_NE(context->FindType("PCG.City.V2.SamplingSource"), nullptr);
    EXPECT_NE(context->FindType("PCG.City.V2.SubdivisionMode"), nullptr);
}

TEST(CityAssetsTest, V2ProfileEnforcesModuleBoundaryWithoutOverwritingPriorOutput)
{
    using namespace sky::pcg::city::v2;
    const char *text =
        R"({"schema":2,"mode":"modules","frontage":14,"depth":14,"cornerWidth":7,"setback":1,"curbHeight":0.15,"maxParcels":256,"selectedLots":[],
        "sampling":{"absoluteLengthError":0.001,"relativeLengthError":0.00001,"chordError":0.005,"maxTangentAngle":0.05,"maxStep":2,"maxSamples":8192,"maxDepth":20},
        "families":[{"id":"stone","wallMaterial":"stone","minFloors":3,"maxFloors":6,"floorHeight":3,"groundHeight":4,"bay":2.8,"fillerMax":1}],
        "modules":[{"token":"roof","family":"stone","role":5,"width":2.8,"height":0.6,"depth":0.6,"weight":1,"source":"assets/roof.glb","uuid":"00000000-0000-4000-8000-000000000001","statistics":"report.json","pivot":[0,0,0],"connectors":{"left":[0,0,0],"right":[2.8,0,0]}}]})";
    ProfileSource output;
    std::string   error;
    ASSERT_TRUE(DecodeProfileSource(text, output, error)) << error;
    ASSERT_EQ(output.modules.size(), 1u);
    EXPECT_EQ(output.modules.front().descriptor.role, ModuleRole::ROOF);
    const auto rejects = [&](auto edit) {
        rapidjson::Document doc;
        doc.Parse(text);
        edit(doc);
        rapidjson::StringBuffer                    buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        ASSERT_TRUE(doc.Accept(writer));
        EXPECT_FALSE(DecodeProfileSource({buffer.GetString(), buffer.GetSize()}, output, error));
        ASSERT_EQ(output.modules.size(), 1u);
        EXPECT_EQ(output.modules.front().descriptor.role, ModuleRole::ROOF);
        EXPECT_FALSE(error.empty());
    };
    for (const auto role : {6u, 256u, UINT32_MAX})
        rejects([&](auto &doc) { doc["modules"][0]["role"].SetUint(role); });
    rejects([](auto &doc) { doc["modules"][0]["pivot"][0].SetInt(1); });
    rejects([](auto &doc) { doc["modules"][0]["connectors"]["right"][0].SetInt(3); });
    rejects([](auto &doc) { doc["mode"].SetString("masses"); });
    rejects([](auto &doc) { doc["schema"].SetInt(3); });
}
TEST(CityAssetsTest, InvalidDecodePreservesExistingDocument)
{
    sky::pcg::city::v2::RecipeSource recipe;
    recipe.seed = 987;
    std::string error;
    for (const char *text : {"[]", "{\"schema\":1,\"schema\":1}", "{\"schema\":1,\"seed\":true}", "{\"schema\":2}"}) {
        EXPECT_FALSE(sky::pcg::city::v2::DecodeRecipeSource(text, recipe, error));
        EXPECT_EQ(recipe.seed, 987u);
        EXPECT_FALSE(error.empty());
    }
}

TEST(CityAssetsTest, BuildingRuleVersionRequiresTheExactV2BuildProfile)
{
    using namespace sky::pcg::city;
    const char *text =
        R"({"schema":2,"recipe":"network.json","profile":"profile.json","appearance":"appearance.json","integration":"integration.json",
        "worldTemplate":"world.json","materialManifest":"materials.json","output":"generated-v2","numericProfile":"citylab-native-v2-mm",
        "materials":{"grass":"grass","asphalt":"asphalt","curb":"curb","paving":"paving","roof":"roof"}})";
    CityBuildDocument       document;
    v2::BuildingRuleVersion version = v2::BuildingRuleVersion::END;
    std::string             error;
    ASSERT_TRUE(DecodeBuildDocument(text, document, error)) << error;
    ASSERT_TRUE(v2::ResolveBuildingRuleVersion(document, version, error)) << error;
    EXPECT_EQ(version, v2::BuildingRuleVersion::V1);
    const auto valid   = document;
    const auto rejects = [&](uint32_t schema, std::string profile) {
        document.schema         = schema;
        document.numericProfile = std::move(profile);
        for (const auto retained : {v2::BuildingRuleVersion::V1, v2::BuildingRuleVersion::END}) {
            version = retained;
            EXPECT_FALSE(v2::ResolveBuildingRuleVersion(document, version, error));
            EXPECT_EQ(version, retained);
            EXPECT_FALSE(error.empty());
        }
    };
    rejects(1, "citylab-poc-v1-cpython313");
    rejects(1, "citylab-native-v2-mm");
    rejects(3, "citylab-native-v2-mm");
    rejects(UINT32_MAX, "citylab-native-v2-mm");
    rejects(2, "citylab-native-v3-mm");
    rejects(2, "");
    document = valid;
    ASSERT_TRUE(v2::ResolveBuildingRuleVersion(document, version, error)) << error;
    EXPECT_EQ(version, v2::BuildingRuleVersion::V1);
    EXPECT_TRUE(error.empty());
}

TEST(CityAssetsTest, OptionalSubdivisionMaxGradeAndNodeElevationDecodeAndRejectInvalid)
{
    using namespace sky::pcg::city::v2;
    const char *profileText =
        R"({"schema":2,"mode":"masses","subdivision":"obb_recursive","maxGrade":0.12,"frontage":14,"depth":14,"cornerWidth":7,"setback":1,
        "curbHeight":0.15,"maxParcels":256,"selectedLots":[],
        "sampling":{"absoluteLengthError":0.001,"relativeLengthError":0.00001,"chordError":0.005,"maxTangentAngle":0.05,"maxStep":2,"maxSamples":8192,"maxDepth":20},
        "families":[{"id":"stone","wallMaterial":"stone","minFloors":3,"maxFloors":6,"floorHeight":3,"groundHeight":4,"bay":2.8,"fillerMax":1}],
        "modules":[]})";
    ProfileSource profile;
    std::string   error;
    ASSERT_TRUE(DecodeProfileSource(profileText, profile, error)) << error;
    const auto core = profile.planning.ToCore();
    EXPECT_EQ(core.subdivision, SubdivisionMode::OBB_RECURSIVE);
    EXPECT_DOUBLE_EQ(core.maxGrade, 0.12);

    const auto badSubdiv =
        R"({"schema":2,"mode":"masses","subdivision":"invalid_mode","frontage":14,"depth":14,"cornerWidth":7,"setback":1,
        "curbHeight":0.15,"maxParcels":256,"selectedLots":[],
        "sampling":{"absoluteLengthError":0.001,"relativeLengthError":0.00001,"chordError":0.005,"maxTangentAngle":0.05,"maxStep":2,"maxSamples":8192,"maxDepth":20},
        "families":[{"id":"stone","wallMaterial":"stone","minFloors":3,"maxFloors":6,"floorHeight":3,"groundHeight":4,"bay":2.8,"fillerMax":1}],
        "modules":[]})";
    EXPECT_FALSE(DecodeProfileSource(badSubdiv, profile, error));
    EXPECT_EQ(profile.planning.subdivision, SubdivisionMode::OBB_RECURSIVE);

    const char *recipeText =
        R"({"schema":1,"seed":7,"nodes":[{"id":"a","x":0,"z":0,"y":0},{"id":"b","x":50,"z":0,"y":2.5},{"id":"c","x":25,"z":50,"y":5.0}],
        "roads":[{"id":"r0","start":"a","end":"b","pathSource":"a.spatialpath","width":8,"sidewalk":3,"rank":0},
                 {"id":"r1","start":"b","end":"c","pathSource":"b.spatialpath","width":8,"sidewalk":3,"rank":0},
                 {"id":"r2","start":"c","end":"a","pathSource":"c.spatialpath","width":8,"sidewalk":3,"rank":0}]})";
    RecipeSource recipe;
    ASSERT_TRUE(DecodeRecipeSource(recipeText, recipe, error)) << error;
    ASSERT_EQ(recipe.nodes.size(), 3u);
    EXPECT_DOUBLE_EQ(recipe.nodes[1].y, 2.5);
    EXPECT_DOUBLE_EQ(recipe.nodes[2].y, 5.0);
}

TEST(CityAssetsTest, ProceduralRecipeAndV2MetropolisProfileDecodeCleanly)
{
    using namespace sky::pcg::city;
    using namespace sky::pcg::city::v2;
    const char *buildDocText =
        R"({"schema":2,"recipe":"recipe.json","profile":"profile.json","appearance":"appearance.json","integration":"integration.json",
        "worldTemplate":"world.json","materialManifest":"materials.json","output":"generated-v2","numericProfile":"citylab-native-v2-metropolis",
        "materials":{"grass":"grass","asphalt":"asphalt","curb":"curb","paving":"paving","roof":"roof"}})";
    CityBuildDocument   doc;
    BuildingRuleVersion version = BuildingRuleVersion::END;
    std::string         error;
    ASSERT_TRUE(DecodeBuildDocument(buildDocText, doc, error)) << error;
    ASSERT_TRUE(ResolveBuildingRuleVersion(doc, version, error)) << error;
    EXPECT_EQ(version, BuildingRuleVersion::V2);

    const char *procRecipe =
        R"({"schema":1,"seed":42,"procedural":{"widthMeters":600,"depthMeters":600,"blockSpanX":120,"blockSpanZ":120,
        "arterialEvery":4,"collectorEvery":2,"organicJitter":0.06,"elevationAmplitude":10,"enableRiver":true,"bridgeSpacingBlocks":2}})";
    RecipeSource recipe;
    ASSERT_TRUE(DecodeRecipeSource(procRecipe, recipe, error)) << error;
    EXPECT_TRUE(recipe.useProcedural);
    EXPECT_DOUBLE_EQ(recipe.procedural.widthMeters, 600.0);
    EXPECT_TRUE(recipe.procedural.enableRiver);
    EXPECT_EQ(recipe.procedural.bridgeSpacingBlocks, 2u);

    const char *profileText =
        R"({"schema":2,"mode":"masses","frontage":18,"depth":18,"cornerWidth":9,"setback":1,"curbHeight":0.15,"maxParcels":0,"selectedLots":[],
        "sampling":{"absoluteLengthError":0.001,"relativeLengthError":0.00001,"chordError":0.005,"maxTangentAngle":0.05,"maxStep":2,"maxSamples":8192,"maxDepth":20},
        "families":[{"id":"cbd_tower","wallMaterial":"glass","minFloors":18,"maxFloors":45,"floorHeight":3.5,"groundHeight":5,"bay":3,"fillerMax":2,
                     "district":"cbd","roofStyle":"parapet","allowSetbackTower":true,"podiumFloors":4,"towerInsetRatio":0.2,"parapetHeight":1.2}],
        "modules":[],
        "streetFurniture":{"lampToken":"street-lamp","lampSpacing":24,"treeSpacing":18}})";
    ProfileSource profile;
    ASSERT_TRUE(DecodeProfileSource(profileText, profile, error)) << error;
    ASSERT_EQ(profile.families.size(), 1u);
    EXPECT_EQ(profile.families[0].district, DistrictKind::CBD);
    EXPECT_EQ(profile.families[0].roofStyle, RoofStyle::PARAPET);
    EXPECT_TRUE(profile.families[0].allowSetbackTower);
    EXPECT_EQ(profile.families[0].maxFloors, 45u);
    EXPECT_EQ(profile.streetFurniture.lampToken, "street-lamp");
}
