//
// Unit tests for ProceduralGeometry primitives/modifiers and .skymesh recipe evaluation/patching.
//

#include <aurora/cook/procedural/ProceduralGeometry.h>
#include <aurora/cook/procedural/ProceduralMeshRecipe.h>

#include <gtest/gtest.h>

#include <cmath>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::aurora::cook;

namespace {

    void ExpectValidGeometry(const GeometryStreams &geo)
    {
        EXPECT_FALSE(geo.positions.empty());
        EXPECT_FALSE(geo.indices.empty());
        EXPECT_EQ(geo.indices.size() % 3, 0u);
        EXPECT_EQ(geo.normals.size(), geo.positions.size());
        EXPECT_EQ(geo.uvs.size(), geo.positions.size());
        EXPECT_EQ(geo.tangents.size(), geo.positions.size());
        for (uint32_t idx : geo.indices) {
            ASSERT_LT(idx, geo.positions.size());
        }
        for (const auto &p : geo.positions) {
            EXPECT_TRUE(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z));
        }
        for (const auto &n : geo.normals) {
            const float len = n.Length();
            EXPECT_NEAR(len, 1.0f, 1e-2f);
        }
    }

} // namespace

TEST(ProceduralGeometryTest, AllPrimitivesProduceValidMeshes)
{
    {
        const auto box = GenerateBox({2.0f, 3.0f, 4.0f}, 2, 2, 2);
        ExpectValidGeometry(box);
        Vector3 bMin, bMax;
        ASSERT_TRUE(ComputeGeometryBounds(box, bMin, bMax));
        EXPECT_NEAR(bMin.x, -1.0f, 1e-4f);
        EXPECT_NEAR(bMax.x, 1.0f, 1e-4f);
        EXPECT_NEAR(bMin.y, -1.5f, 1e-4f);
        EXPECT_NEAR(bMax.y, 1.5f, 1e-4f);
        EXPECT_NEAR(bMin.z, -2.0f, 1e-4f);
        EXPECT_NEAR(bMax.z, 2.0f, 1e-4f);
    }

    {
        const auto torus = GenerateTorus(1.0f, 0.25f, 24, 12);
        ExpectValidGeometry(torus);
        Vector3 bMin, bMax;
        ASSERT_TRUE(ComputeGeometryBounds(torus, bMin, bMax));
        EXPECT_NEAR(bMax.x, 1.25f, 1e-2f);
        EXPECT_NEAR(bMax.y, 0.25f, 1e-2f);
    }

    {
        const auto stairs = GenerateStairs(2.0f, 1.5f, 3.0f, 6);
        ExpectValidGeometry(stairs);
        Vector3 bMin, bMax;
        ASSERT_TRUE(ComputeGeometryBounds(stairs, bMin, bMax));
        EXPECT_NEAR(bMax.y - bMin.y, 1.5f, 1e-4f);
    }

    {
        const auto arch = GenerateArch(2.0f, 1.5f, 0.5f, 0.25f, 16);
        ExpectValidGeometry(arch);
        Vector3 bMin, bMax;
        ASSERT_TRUE(ComputeGeometryBounds(arch, bMin, bMax));
        // Arch ring must align with pillars centered in Z in [-0.25, +0.25].
        EXPECT_NEAR(bMin.z, -0.25f, 1e-4f);
        EXPECT_NEAR(bMax.z, 0.25f, 1e-4f);
        // Verify outward triangle winding via positive signed volume of the closed arch geometry.
        double signedVol6 = 0.0;
        for (size_t i = 0; i + 2 < arch.indices.size(); i += 3) {
            const Vector3 &a = arch.positions[arch.indices[i]];
            const Vector3 &b = arch.positions[arch.indices[i + 1]];
            const Vector3 &c = arch.positions[arch.indices[i + 2]];
            signedVol6 += static_cast<double>(a.Dot(b.Cross(c)));
        }
        EXPECT_GT(signedVol6, 0.1);
    }

    {
        // Concave L-shape polygon to verify ear-clipping triangulation (extruded along +Y) and negative height safety.
        const std::vector<Vector2> poly = {
            {0.0f, 0.0f}, {2.0f, 0.0f}, {2.0f, 0.5f},
            {0.5f, 0.5f}, {0.5f, 2.0f}, {0.0f, 2.0f}
        };
        const auto extruded = GenerateExtrude(poly, 0.4f, true, true);
        ExpectValidGeometry(extruded);
        Vector3 bMin, bMax;
        ASSERT_TRUE(ComputeGeometryBounds(extruded, bMin, bMax));
        EXPECT_NEAR(bMax.y - bMin.y, 0.4f, 1e-4f);
        // L-shape area = 2*0.5 + 1.5*0.5 = 1.75; volume * 6 = 1.75 * 0.4 * 6 = 4.2 (verifies outward winding on caps + side walls).
        double extVol6 = 0.0;
        for (size_t i = 0; i + 2 < extruded.indices.size(); i += 3) {
            const Vector3 &a = extruded.positions[extruded.indices[i]];
            const Vector3 &b = extruded.positions[extruded.indices[i + 1]];
            const Vector3 &c = extruded.positions[extruded.indices[i + 2]];
            extVol6 += static_cast<double>(a.Dot(b.Cross(c)));
        }
        EXPECT_NEAR(extVol6, 4.2, 1e-2);

        const auto negExtruded = GenerateExtrude(poly, -0.4f, true, true);
        ExpectValidGeometry(negExtruded);
        ASSERT_TRUE(ComputeGeometryBounds(negExtruded, bMin, bMax));
        EXPECT_NEAR(bMin.y, -0.2f, 1e-4f);
        EXPECT_NEAR(bMax.y, 0.2f, 1e-4f);
    }

    {
        const std::vector<Vector2> profile = {
            {0.1f, 0.0f}, {0.4f, 0.2f}, {0.25f, 0.8f}, {0.35f, 1.2f}
        };
        const auto vase = GenerateLathe(profile, 24);
        ExpectValidGeometry(vase);
    }

    {
        const std::vector<Vector3> path = {
            {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 2.0f, 0.0f}, {2.0f, 2.0f, 1.0f}
        };
        const std::vector<Vector2> section = {
            {-0.1f, -0.1f}, {0.1f, -0.1f}, {0.1f, 0.1f}, {-0.1f, 0.1f}
        };
        const auto pipe = GenerateSweep(section, path, {}, true, true);
        ExpectValidGeometry(pipe);
    }

    {
        const std::vector<Vector3> pos = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        const std::vector<uint32_t> idx = {0, 1, 2};
        const auto raw = BuildRawMesh(pos, idx, {}, {}, false);
        ExpectValidGeometry(raw);
    }
}

TEST(ProceduralGeometryTest, ModifiersPreserveValidityAndTransformGeometry)
{
    auto box = GenerateBox({1.0f, 2.0f, 1.0f}, 2, 6, 2);
    ApplyTaperModifier(box, 0.5f, GeometryAxis::Y);
    ApplyTwistModifier(box, 0.785398f, GeometryAxis::Y);
    ApplyBendModifier(box, 0.523599f, GeometryAxis::Y);
    ApplyNoiseDisplaceModifier(box, 0.02f, 2.0f, 42u);
    ExpectValidGeometry(box);

    auto    half  = GenerateBox({0.5f, 1.0f, 0.5f});
    Matrix4 shift = Matrix4::Identity();
    shift.Translate({0.5f, 0.0f, 0.0f});
    TransformGeometry(half, shift);
    const uint32_t beforeIdx = static_cast<uint32_t>(half.indices.size());
    const auto     mirrored  = MirrorGeometry(half, true, false, false, true);
    ExpectValidGeometry(mirrored);
    EXPECT_EQ(mirrored.indices.size(), beforeIdx * 2u);
    Vector3 bMin, bMax;
    ASSERT_TRUE(ComputeGeometryBounds(mirrored, bMin, bMax));
    // Singular transform matrix must never produce NaN normals.
    auto    flat = GenerateBox({1.0f, 1.0f, 1.0f});
    Matrix4 zeroX = Matrix4::Identity();
    zeroX[0][0]   = 0.0f;
    TransformGeometry(flat, zeroX);
    for (const auto &n : flat.normals) {
        EXPECT_TRUE(std::isfinite(n.x) && std::isfinite(n.y) && std::isfinite(n.z));
    }
}

TEST(ProceduralMeshRecipeTest, EvaluateMultiMaterialTableAndBottomCenterPivot)
{
    const char *kTableRecipe = R"({
      "version": 1,
      "pivot": "bottom_center",
      "optimize": true,
      "materials": [
        { "name": "wood" },
        { "name": "metal" }
      ],
      "nodes": [
        {
          "id": "top",
          "op": "box",
          "size": [1.6, 0.08, 0.9],
          "transform": { "translation": [0.0, 0.76, 0.0] },
          "material": "wood"
        },
        {
          "id": "leg_fl",
          "op": "cylinder",
          "radius": 0.04,
          "height": 0.72,
          "segments": 12,
          "transform": { "translation": [0.7, 0.36, 0.35] },
          "material": "metal",
          "modifiers": [
            { "type": "mirror", "axis": "x" },
            { "type": "mirror", "axis": "z" }
          ]
        }
      ]
    })";

    ProceduralMeshResult res;
    const auto           status = EvaluateProceduralMeshRecipe(kTableRecipe, res);
    ASSERT_TRUE(status.Ok()) << status.message;
    EXPECT_EQ(res.materials.size(), 2u);
    ASSERT_EQ(res.parts.size(), 2u);
    // Verify named material slot bindings ("wood" -> 0, "metal" -> 1).
    EXPECT_EQ(res.parts[0].materialIndex, 0u);
    EXPECT_EQ(res.parts[1].materialIndex, 1u);
    // Verify chained singular-axis mirrors ("axis": "x" + "axis": "z") generated all 4 legs symmetrically.
    Vector3 legsMin, legsMax;
    ASSERT_TRUE(ComputeGeometryBounds(res.parts[1].streams, legsMin, legsMax));
    EXPECT_LT(legsMin.x, -0.65f);
    EXPECT_GT(legsMax.x, 0.65f);
    EXPECT_LT(legsMin.z, -0.30f);
    EXPECT_GT(legsMax.z, 0.30f);
    EXPECT_GT(res.vertexCount, 24u);
    EXPECT_GT(res.triangleCount, 12u);

    // bottom_center pivot aligns min.y to 0 and centers X/Z around 0.
    EXPECT_NEAR(res.boundsMin.y, 0.0f, 1e-4f);
    EXPECT_NEAR(res.boundsMax.y, 0.80f, 1e-3f);
    EXPECT_NEAR((res.boundsMin.x + res.boundsMax.x) * 0.5f, 0.0f, 1e-4f);
    EXPECT_NEAR((res.boundsMin.z + res.boundsMax.z) * 0.5f, 0.0f, 1e-4f);
}

TEST(ProceduralMeshRecipeTest, GroupArraysAndIncrementalPatching)
{
    const char *kBase = R"({
      "version": 1,
      "pivot": "bottom_center",
      "materials": [{ "name": "stone" }],
      "nodes": [
        {
          "id": "column_group",
          "op": "group",
          "children": [
            { "id": "shaft", "op": "cylinder", "radius": 0.2, "height": 2.0, "segments": 16, "material": "stone" },
            { "id": "cap", "op": "box", "size": [0.6, 0.15, 0.6], "transform": { "translation": [0.0, 1.075, 0.0] }, "material": "stone" }
          ],
          "modifiers": [
            { "type": "linear_array", "count": 3, "offset": [1.5, 0.0, 0.0] }
          ]
        }
      ]
    })";

    ProceduralMeshResult baseRes;
    ASSERT_TRUE(EvaluateProceduralMeshRecipe(kBase, baseRes).Ok());
    const uint32_t baseTris = baseRes.triangleCount;
    // Group linear_array(count=3, offset=[1.5,0,0]) must replicate all children across 3m X span.
    EXPECT_GT(baseRes.boundsMax.x - baseRes.boundsMin.x, 3.0f);

    const char *kPatch = R"({
      "pivot": "center",
      "upsertNodes": [
        { "id": "ring", "op": "torus", "majorRadius": 0.8, "minorRadius": 0.1, "material": "stone" }
      ],
      "removeNodeIds": ["cap"]
    })";

    std::string patchedJson;
    const auto  patchStatus = PatchProceduralMeshRecipeJson(kBase, kPatch, patchedJson);
    ASSERT_TRUE(patchStatus.Ok()) << patchStatus.message;
    // Nested child node "cap" inside column_group.children must actually be removed.
    EXPECT_EQ(patchedJson.find("\"cap\""), std::string::npos);

    ProceduralMeshResult patchedRes;
    ASSERT_TRUE(EvaluateProceduralMeshRecipe(patchedJson, patchedRes).Ok());
    EXPECT_EQ(patchedRes.pivot, ProceduralPivotMode::CENTER);
    EXPECT_EQ(patchedRes.parts.size(), 2u); // shaft (linear_array x3) + ring
    EXPECT_NE(patchedRes.triangleCount, baseTris);
    EXPECT_NEAR((patchedRes.boundsMin.y + patchedRes.boundsMax.y) * 0.5f, 0.0f, 1e-4f);
}

TEST(ProceduralMeshRecipeTest, LocalModifiersApplyBeforeWorldTransformAndBudgetsAreEnforced)
{
    // A box translated to X=10 with local taper must remain centered at X=10 (not tapered toward world X=0).
    const char *kTranslatedTaper = R"({
      "version": 1,
      "nodes": [
        {
          "id": "pillar",
          "op": "box",
          "size": [1.0, 2.0, 1.0],
          "transform": { "translation": [10.0, 0.0, 0.0] },
          "modifiers": [
            { "type": "taper", "factor": 0.5, "axis": "y" }
          ]
        }
      ]
    })";
    ProceduralMeshResult res;
    ASSERT_TRUE(EvaluateProceduralMeshRecipe(kTranslatedTaper, res).Ok());
    EXPECT_NEAR((res.boundsMin.x + res.boundsMax.x) * 0.5f, 10.0f, 1e-4f);
    EXPECT_NEAR(res.boundsMax.x - res.boundsMin.x, 1.0f, 1e-4f);
}

TEST(ProceduralMeshRecipeTest, RejectsInvalidSchemaAndEmptyNodes)
{
    ProceduralMeshResult res;
    EXPECT_FALSE(EvaluateProceduralMeshRecipe("not json", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":99,"nodes":[]})", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":1,"nodes":[]})", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":1,"nodes":[{"op":"unknown_op"}]})", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":1,"materials":[{"name":"wood"}],"nodes":[{"op":"box","material":"missing"}]})", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":1,"nodes":[{"op":"box","materialSlot":999999}]})", res).Ok());
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(R"({"version":1,"nodes":[{"op":"box","transform":{"scale":[0,1,1]}}]})", res).Ok());
    // Chained array + mirror expansion exceeding triangle/vertex budget (786k verts / 393k tris) must fail cleanly before OOM.
    EXPECT_FALSE(EvaluateProceduralMeshRecipe(
                     R"({"version":1,"nodes":[{"op":"box","modifiers":[{"type":"linear_array","count":128},{"type":"linear_array","count":128},{"type":"mirror","axis":"x"}]}]})",
                     res)
                     .Ok());
}
