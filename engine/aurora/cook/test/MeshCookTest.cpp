//
// Mesh cook pipeline tests: source import, assembly, optimization,
// asset writer round-trips, config presets.
//

#include <aurora/cook/lodgroup/HlodClusterBuilder.h>
#include <aurora/cook/mesh/MeshAssembler.h>
#include <aurora/cook/mesh/MeshAssetWriter.h>
#include <aurora/cook/mesh/MeshBuildConfig.h>
#include <aurora/cook/mesh/MeshOptimizer.h>
#include <aurora/cook/mesh/MeshSource.h>

#include <aurora/rhi/Core.h>
#include <aurora/rhi/VertexSemantic.h>
#include <core/archive/MemoryStreamArchive.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/JsonArchive.h>

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::cook;

namespace {

    const char *kQuadObj = R"(
v 0 0 0
v 1 0 0
v 1 1 0
v 0 1 0
vt 0 0
vt 1 0
vt 1 1
vt 0 1
vn 0 0 1
usemtl testmat
f 1/1/1 2/2/1 3/3/1
f 1/1/1 3/3/1 4/4/1
)";

    std::vector<uint8_t> ToBytes(const char *str)
    {
        return {str, str + std::strlen(str)};
    }

    CookedMesh CookQuad(const MeshBuildConfig &config = {})
    {
        CookMeshSource source;
        EXPECT_TRUE(LoadMeshSource(ToBytes(kQuadObj), ".obj", source));

        CookedMesh             mesh;
        MeshAssembler::Payload assemble;
        assemble.source = &source;
        assemble.config = &config;
        assemble.out    = &mesh;
        MeshAssembler(assemble).DoWork();
        return mesh;
    }

    template <typename T>
    void RoundTrip(const T &in, T &out)
    {
        OMemoryArchive      outArchive;
        BinaryOutputArchive writer(outArchive);
        in.Save(writer);

        IMemoryArchive     inArchive(outArchive.Data(), outArchive.Size());
        BinaryInputArchive reader(inArchive);
        out.Load(reader);
    }

} // namespace

TEST(MeshCookSourceTest, ParseObjQuad)
{
    CookMeshSource source;
    ASSERT_TRUE(LoadMeshSource(ToBytes(kQuadObj), ".obj", source));

    ASSERT_EQ(source.primitives.size(), 1u);
    const auto &prim = source.primitives[0];
    // assimp expands face-corner vertex triplets (pos/uv/normal); the quad
    // yields 6 vertices for 2 triangles
    EXPECT_EQ(prim.positions.size(), 6u);
    EXPECT_EQ(prim.indices.size(), 6u);
    EXPECT_FALSE(prim.normals.empty());
    EXPECT_FALSE(prim.uvs.empty());
    EXPECT_FALSE(source.Skinned());
    ASSERT_EQ(source.materialNames.size(), 1u);
    EXPECT_EQ(source.materialNames[0], "testmat");
    EXPECT_EQ(prim.materialIndex, 0u);
}

TEST(MeshCookSourceTest, RejectGarbage)
{
    CookMeshSource source;
    EXPECT_FALSE(LoadMeshSource(ToBytes("not a mesh"), ".obj", source));
}

TEST(MeshCookSourceTest, NamedMaterialsResolvePerBindingAndPreserveOutputOnFailure)
{
    std::vector<CookMeshSource> sources(2);
    sources[0].materialNames             = {"stone", "glass"};
    sources[1].materialNames             = {"glass", "stone"};
    const std::string              stone = "10000000-0000-0000-0000-000000000001";
    const std::string              glass = "10000000-0000-0000-0000-000000000002";
    const std::string              valid = "{\"stone\":\"" + stone + "\",\"glass\":\"" + glass + "\"}";
    std::vector<std::vector<Uuid>> slots;
    ASSERT_TRUE(ResolveMeshSourceMaterials({}, sources, valid, slots));
    ASSERT_EQ(slots.size(), 2U);
    EXPECT_EQ(slots[0], (std::vector<Uuid>{Uuid::CreateFromString(stone), Uuid::CreateFromString(glass)}));
    EXPECT_EQ(slots[1], (std::vector<Uuid>{Uuid::CreateFromString(glass), Uuid::CreateFromString(stone)}));
    const auto previous = slots;
    for (const auto &invalid :
         {std::string("[]"), std::string("{}"), std::string("{\"stone\":4}"), "{\"stone\":\"" + stone + "\"}",
          "{\"stone\":\"" + stone + "\",\"stone\":\"" + glass + "\"}", valid.substr(0, valid.size() - 1) + ",\"unused\":\"" + stone + "\"}",
          std::string("{\"stone\":\"g0000000-0000-0000-0000-000000000001\"}"), std::string("{\"stone\":\"00000000-0000-0000-0000-000000000000\"}")}) {
        EXPECT_FALSE(ResolveMeshSourceMaterials({}, sources, invalid, slots)) << invalid;
        EXPECT_EQ(slots, previous);
    }
    MeshBuildConfig fallback;
    fallback.defaultMaterial = Uuid::CreateFromString(stone);
    ASSERT_TRUE(ResolveMeshSourceMaterials(fallback, sources, {}, slots));
    EXPECT_EQ(slots[0], (std::vector<Uuid>(2, fallback.defaultMaterial)));
}

TEST(MeshCookAssembleTest, InterleavedStreamLayout)
{
    const CookedMesh mesh = CookQuad();

    EXPECT_EQ(mesh.vertexCount, 6u);
    EXPECT_EQ(mesh.indexCount, 6u);
    EXPECT_EQ(mesh.indexType, static_cast<uint32_t>(IndexType::U16));
    ASSERT_EQ(mesh.subMeshes.size(), 1u);
    EXPECT_EQ(mesh.subMeshes[0].indexOffset, 0u);
    EXPECT_EQ(mesh.subMeshes[0].indexCount, 6u);

    // CalcTangentSpace runs on sources with normals+uvs: POSITION 12 +
    // NORMAL 12 + TANGENT 16 + UV1 8 = 48
    bool hasTangent = false;
    for (const auto &attr : mesh.attributes) {
        if (attr.semantic == static_cast<uint8_t>(VertexSemantic::TANGENT)) {
            hasTangent = true;
        }
    }
    EXPECT_TRUE(hasTangent);
    EXPECT_EQ(mesh.vertexStride, 48u);
    EXPECT_EQ(mesh.vertexData.size(), static_cast<size_t>(mesh.vertexStride) * mesh.vertexCount);
    EXPECT_EQ(mesh.indexData.size(), static_cast<size_t>(mesh.indexCount) * 2);

    // attributes are tightly packed in declaration order
    uint32_t offset = 0;
    for (const auto &attr : mesh.attributes) {
        EXPECT_EQ(attr.offset, offset);
        offset = attr.offset + 0; // checked via stride accumulation below
        switch (static_cast<VertexSemantic>(attr.semantic)) {
        case VertexSemantic::POSITION:
        case VertexSemantic::NORMAL: offset += 12; break;
        case VertexSemantic::TANGENT:
        case VertexSemantic::WEIGHTS:
        case VertexSemantic::COLOR: offset += 16; break;
        case VertexSemantic::UV1: offset += 8; break;
        case VertexSemantic::JOINTS: offset += 4; break;
        default: break;
        }
    }
    EXPECT_EQ(offset, mesh.vertexStride);

    // bounds of the quad
    EXPECT_FLOAT_EQ(mesh.bounds.min.x, 0.f);
    EXPECT_FLOAT_EQ(mesh.bounds.min.y, 0.f);
    EXPECT_FLOAT_EQ(mesh.bounds.max.x, 1.f);
    EXPECT_FLOAT_EQ(mesh.bounds.max.y, 1.f);
}

TEST(MeshCookAssembleTest, TangentsCanBeDisabled)
{
    MeshBuildConfig config;
    config.tangents       = false;
    const CookedMesh mesh = CookQuad(config);
    for (const auto &attr : mesh.attributes) {
        EXPECT_NE(attr.semantic, static_cast<uint8_t>(VertexSemantic::TANGENT));
    }
}

TEST(MeshCookOptimizeTest, PreservesCountsAndRanges)
{
    CookedMesh             mesh = CookQuad();
    MeshOptimizer::Payload optimize;
    optimize.mesh = &mesh;
    MeshOptimizer(optimize).DoWork();

    EXPECT_EQ(mesh.indexCount, 6u);
    EXPECT_EQ(mesh.vertexCount, 6u);
    ASSERT_EQ(mesh.subMeshes.size(), 1u);
    EXPECT_EQ(mesh.subMeshes[0].indexCount, 6u);
    EXPECT_EQ(mesh.indexData.size(), static_cast<size_t>(mesh.indexCount) * 2);
    EXPECT_EQ(mesh.vertexData.size(), static_cast<size_t>(mesh.vertexStride) * mesh.vertexCount);
}

TEST(MeshCookWriterTest, MeshAssetRoundTrip)
{
    CookedMesh mesh = CookQuad();

    Uuid          skeleton; // no skeleton
    MeshAssetData data;
    WriteMeshAsset(mesh, data);
    EXPECT_EQ(data.version, MeshAssetData::CURRENT_VERSION);
    EXPECT_FALSE(data.HasSkinInputs());
    EXPECT_EQ(data.vertexSize, mesh.vertexData.size());
    EXPECT_EQ(data.indexSize, mesh.indexData.size());

    MeshAssetData loaded;
    RoundTrip(data, loaded);
    EXPECT_EQ(loaded.vertexStride, data.vertexStride);
    EXPECT_EQ(loaded.vertexCount, data.vertexCount);
    EXPECT_EQ(loaded.indexCount, data.indexCount);
    EXPECT_EQ(loaded.indexType, data.indexType);
    ASSERT_EQ(loaded.attributes.size(), data.attributes.size());
    EXPECT_EQ(loaded.vertexOffset, data.vertexOffset);
    EXPECT_EQ(loaded.vertexSize, data.vertexSize);
    EXPECT_EQ(loaded.indexOffset, data.indexOffset);
    EXPECT_EQ(loaded.indexSize, data.indexSize);
    ASSERT_EQ(loaded.subMeshes.size(), data.subMeshes.size());
    EXPECT_FLOAT_EQ(loaded.bounds.center.x, data.bounds.center.x);
    EXPECT_FLOAT_EQ(loaded.bounds.extent.y, data.bounds.extent.y);
}

TEST(MeshCookWriterTest, VersionMismatchRejected)
{
    MeshAssetData data;
    CookedMesh    mesh = CookQuad();
    WriteMeshAsset(mesh, data);
    data.version = 1; // v1 payloads must be rejected by the current loader

    MeshAssetData loaded;
    RoundTrip(data, loaded);
    EXPECT_EQ(loaded.vertexSize, 0u);
    EXPECT_TRUE(loaded.attributes.empty());
}

TEST(MeshCookConfigTest, LoadJsonAndResolve)
{
    const char *json =
        R"({"defaultBundle":"mesh_pc","bundles":{"common":{"tangents":true,"optimize":true},"mesh_pc":{"tangents":true,"optimize":true,"defaultMaterial":"12345678-1234-1234-1234-123456789ABC"}}})";
    MeshBuildPresets presets;
    ASSERT_TRUE(presets.LoadJson(json));

    ASSERT_EQ(presets.bundles.size(), 2u);

    std::string            key;
    const MeshBuildConfig *cfg = presets.Resolve("mesh_pc", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(key, "mesh_pc");
    EXPECT_TRUE(cfg->optimize);
    EXPECT_EQ(cfg->defaultMaterial, Uuid::CreateFromString("12345678-1234-1234-1234-123456789ABC"));

    // unknown key falls back to the default bundle
    cfg = presets.Resolve("does_not_exist", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(key, "mesh_pc");
}

TEST(MeshCookConfigTest, InvalidDefaultMaterialPreservesConfiguration)
{
    MeshBuildPresets presets;
    presets.defaultBundle = "previous";
    presets.bundles.clear();
    presets.bundles["previous"] = {};
    for (const auto *json : {R"({"bundles":{"common":{"defaultMaterial":17}}})", R"({"bundles":{"common":{"defaultMaterial":"invalid"}}})",
                             R"({"bundles":{"common":{"defaultMaterial":"12345678X1234-1234-1234-123456789ABC"}}})",
                             R"({"bundles":{"common":{"defaultMaterial":"X2345678-1234-1234-1234-123456789ABC"}}})",
                             R"({"bundles":{"common":{"defaultMaterial":"00000000-0000-0000-0000-000000000000"}}})",
                             R"({"bundles":{"common":{"optimize":17}}})", R"({"bundles":null})", "[]", "invalid"}) {
        EXPECT_FALSE(presets.LoadJson(json));
        EXPECT_EQ(presets.defaultBundle, "previous");
        ASSERT_EQ(presets.bundles.size(), 1u);
        EXPECT_TRUE(presets.bundles.contains("previous"));
    }
}

TEST(MeshCookWriterTest, MaterialBindingHasNoImplicitFallbackAndPreservesValidOutput)
{
    Asset<Mesh> asset;
    const auto  material = Uuid::Create();
    asset.Data().subMeshes.resize(1);
    asset.Data().subMeshes.front().materialIndex = 2;
    asset.Data().materials                       = {material};
    EXPECT_FALSE(BindMeshMaterials(asset, {}));
    EXPECT_EQ(asset.Data().materials, std::vector<Uuid>{material});
    const std::vector<Uuid> supplied(3, material);
    ASSERT_TRUE(BindMeshMaterials(asset, supplied));
    EXPECT_EQ(asset.Data().materials, supplied);
    asset.Data().subMeshes.front().materialIndex = 8192;
    EXPECT_FALSE(BindMeshMaterials(asset, supplied));
    EXPECT_EQ(asset.Data().materials, supplied);
}

TEST(MeshCookConfigTest, CommonOverridesDefaultsAndReloadKeepsOnlyDeclaredBundles)
{
    MeshBuildPresets presets;
    ASSERT_TRUE(presets.LoadJson(
        R"({"bundles":{"common":{"tangents":false,"optimize":false,"skinning":false,"defaultMaterial":"12345678-1234-1234-1234-123456789ABC"}}})"));
    ASSERT_EQ(presets.bundles.size(), 1u);
    std::string key;
    const auto *config = presets.Resolve("common", key);
    ASSERT_NE(config, nullptr);
    EXPECT_FALSE(config->tangents);
    EXPECT_FALSE(config->optimize);
    EXPECT_FALSE(config->skinning);
    EXPECT_EQ(config->defaultMaterial, Uuid::CreateFromString("12345678-1234-1234-1234-123456789ABC"));
    ASSERT_TRUE(presets.LoadJson(R"({"defaultBundle":"custom","bundles":{"custom":{"optimize":false}}})"));
    ASSERT_EQ(presets.bundles.size(), 1u);
    EXPECT_FALSE(presets.bundles.contains("common"));
    config = presets.Resolve("common", key);
    ASSERT_NE(config, nullptr);
    EXPECT_EQ(key, "custom");
    EXPECT_FALSE(config->optimize);
    EXPECT_FALSE(config->defaultMaterial);
}

TEST(MeshCookConfigTest, LoadJsonParsesAndValidatesLodSettings)
{
    MeshBuildPresets presets;
    ASSERT_TRUE(presets.LoadJson(
        R"({"bundles":{"city":{"lodLevels":4,"lodTargetRatio":0.45,"lodTargetError":0.03,"lodDistanceScale":5.0}}})"));
    std::string key;
    const auto *cfg = presets.Resolve("city", key);
    ASSERT_NE(cfg, nullptr);
    EXPECT_EQ(cfg->lodLevels, 4u);
    EXPECT_FLOAT_EQ(cfg->lodTargetRatio, 0.45f);
    EXPECT_FLOAT_EQ(cfg->lodTargetError, 0.03f);
    EXPECT_FLOAT_EQ(cfg->lodDistanceScale, 5.0f);

    EXPECT_FALSE(presets.LoadJson(R"({"bundles":{"bad":{"lodLevels":0}}})"));
    EXPECT_FALSE(presets.LoadJson(R"({"bundles":{"bad":{"lodLevels":9}}})"));
    EXPECT_FALSE(presets.LoadJson(R"({"bundles":{"bad":{"lodTargetRatio":1.0}}})"));
    EXPECT_FALSE(presets.LoadJson(R"({"bundles":{"bad":{"lodTargetError":0.0}}})"));
    EXPECT_FALSE(presets.LoadJson(R"({"bundles":{"bad":{"lodDistanceScale":0.0}}})"));
}

TEST(MeshCookWriterTest, MeshOptimizerGeneratesSimplifiedExtraLodsAndRoundTripsV7)
{
    // Build a 16x16 subdivided terrain-like patch (512 triangles) so meshopt_simplify produces multiple LODs.
    constexpr uint32_t  kGrid = 16;
    CookMeshSource      source;
    MeshSourcePrimitive prim;
    prim.transform = Matrix4::Identity();
    for (uint32_t z = 0; z <= kGrid; ++z) {
        for (uint32_t x = 0; x <= kGrid; ++x) {
            const float fx = static_cast<float>(x);
            const float fz = static_cast<float>(z);
            const float fy = 0.25f * std::sin(fx * 0.5f) * std::cos(fz * 0.5f);
            prim.positions.push_back({fx, fy, fz});
            prim.normals.push_back({0.f, 1.f, 0.f});
            prim.uvs.push_back({fx / float(kGrid), fz / float(kGrid)});
        }
    }
    for (uint32_t z = 0; z < kGrid; ++z) {
        for (uint32_t x = 0; x < kGrid; ++x) {
            const uint32_t i0 = z * (kGrid + 1) + x;
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + (kGrid + 1);
            const uint32_t i3 = i2 + 1;
            prim.indices.insert(prim.indices.end(), {i0, i2, i1, i1, i2, i3});
        }
    }
    source.primitives.push_back(std::move(prim));
    source.materialNames = {"surface"};

    MeshBuildConfig cfg;
    cfg.lodLevels        = 3;
    cfg.lodTargetRatio   = 0.5f;
    cfg.lodTargetError   = 0.05f;
    cfg.lodDistanceScale = 4.0f;

    CookedMesh cooked;
    ASSERT_TRUE(MeshAssembler({&source, &cfg, &cooked}).DoWork());
    ASSERT_TRUE(MeshOptimizer({&cooked, &cfg}).DoWork());
    ASSERT_EQ(cooked.extraLods.size(), 2u);
    EXPECT_GT(cooked.indexCount, cooked.extraLods[0].indexCount);
    EXPECT_GT(cooked.extraLods[0].indexCount, cooked.extraLods[1].indexCount);
    EXPECT_GT(cooked.extraLods[0].distance, 0.f);
    EXPECT_GT(cooked.extraLods[1].distance, cooked.extraLods[0].distance);

    MeshAssetData written;
    WriteMeshAsset(cooked, written);
    ASSERT_EQ(written.extraLods.size(), 2u);
    ASSERT_EQ(written.extraLodIndexData.size(), 2u);

    MeshAssetData loaded;
    RoundTrip(written, loaded);
    EXPECT_TRUE(loaded.IsLoadValid()) << loaded.validation.message;
    ASSERT_EQ(loaded.extraLods.size(), 2u);
    EXPECT_FLOAT_EQ(loaded.extraLods[0].distance, written.extraLods[0].distance);
    EXPECT_FLOAT_EQ(loaded.extraLods[1].distance, written.extraLods[1].distance);
    EXPECT_EQ(loaded.extraLods[0].indexCount, written.extraLods[0].indexCount);
    EXPECT_EQ(loaded.extraLods[1].indexCount, written.extraLods[1].indexCount);
    EXPECT_EQ(loaded.extraLods[0].indexOffset, written.indexOffset + written.indexSize);
    EXPECT_EQ(loaded.extraLods[1].indexOffset, written.extraLods[0].indexOffset + written.extraLods[0].indexSize);
}

TEST(HlodClusterBuilderTest, GroupsBySpatialGridMergesAndSimplifiesToValidV7Proxy)
{
    auto makeSubdividedPatch = [](float ox, float oz, const Vector4 &color, const Uuid &mat) {
        constexpr uint32_t kGrid = 8;
        HlodSourceMesh     src;
        src.worldTransform = Matrix4::Identity();
        src.worldTransform.v[12] = ox;
        src.worldTransform.v[14] = oz;
        src.baseColor = color;
        src.material  = mat;
        for (uint32_t z = 0; z <= kGrid; ++z) {
            for (uint32_t x = 0; x <= kGrid; ++x) {
                const float fx = static_cast<float>(x) * 4.f;
                const float fz = static_cast<float>(z) * 4.f;
                const float fy = 0.5f * std::sin(fx * 0.25f) * std::cos(fz * 0.25f);
                src.positions.push_back({fx, fy, fz});
                src.normals.push_back({0.f, 1.f, 0.f});
                src.uvs.push_back({float(x) / float(kGrid), float(z) / float(kGrid)});
            }
        }
        for (uint32_t z = 0; z < kGrid; ++z) {
            for (uint32_t x = 0; x < kGrid; ++x) {
                const uint32_t i0 = z * (kGrid + 1) + x;
                const uint32_t i1 = i0 + 1;
                const uint32_t i2 = i0 + (kGrid + 1);
                const uint32_t i3 = i2 + 1;
                src.indices.insert(src.indices.end(), {i0, i2, i1, i1, i2, i3});
            }
        }
        return src;
    };

    const Uuid matA = Uuid::CreateWithSeed(1001);
    const Uuid matB = Uuid::CreateWithSeed(1002);
    const Uuid proxyMat = Uuid::CreateWithSeed(1003);

    // 2 buildings in cluster (0, 0), 1 building in cluster (1, 0) at 512m grid size.
    std::vector<HlodSourceMesh> items;
    items.push_back(makeSubdividedPatch(50.f, 50.f, {0.8f, 0.7f, 0.6f, 1.f}, matA));
    items.push_back(makeSubdividedPatch(200.f, 120.f, {0.5f, 0.6f, 0.7f, 1.f}, matB));
    items.push_back(makeSubdividedPatch(600.f, 100.f, {0.4f, 0.4f, 0.5f, 1.f}, matA));

    HlodBuildConfig cfg;
    cfg.clusterSize         = 512.f;
    cfg.targetRatio         = 0.25f;
    cfg.maxClusterTriangles = 1024;
    cfg.targetError         = 0.1f;
    cfg.mergeMaterials      = true;
    cfg.proxyMaterial       = proxyMat;

    std::vector<HlodClusterProxy> clusters;
    const auto status = BuildHlodClusters(items, cfg, clusters);
    ASSERT_TRUE(status) << status.message;
    ASSERT_EQ(clusters.size(), 2u);

    // Cluster (0, 0) merged 2 items (256 tris) and simplified significantly.
    EXPECT_EQ(clusters[0].gridX, 0);
    EXPECT_EQ(clusters[0].gridZ, 0);
    EXPECT_EQ(clusters[0].sourceItemCount, 2u);
    EXPECT_EQ(clusters[0].sourceTriangleCount, 256u);
    EXPECT_GT(clusters[0].proxyTriangleCount, 0u);
    EXPECT_LT(clusters[0].proxyTriangleCount, clusters[0].sourceTriangleCount);
    ASSERT_EQ(clusters[0].asset.materials.size(), 1u);
    EXPECT_EQ(clusters[0].asset.materials[0], proxyMat);

    // Cluster (1, 0) has 1 item (128 tris).
    EXPECT_EQ(clusters[1].gridX, 1);
    EXPECT_EQ(clusters[1].gridZ, 0);
    EXPECT_EQ(clusters[1].sourceItemCount, 1u);
    EXPECT_LT(clusters[1].proxyTriangleCount, clusters[1].sourceTriangleCount);

    // Verify generated proxy MeshAssetData round-trips cleanly as valid v7 asset.
    MeshAssetData loaded;
    RoundTrip(clusters[0].asset, loaded);
    EXPECT_TRUE(loaded.IsLoadValid()) << loaded.validation.message;
    EXPECT_EQ(loaded.indexCount, clusters[0].proxyTriangleCount * 3u);
    EXPECT_EQ(loaded.materials, clusters[0].asset.materials);

    // Also verify ExtractHlodSourceFromCooked round-trips a CookedMesh into HLOD input.
    HlodSourceMesh extracted;
    const auto     extractStatus = ExtractHlodSourceFromCooked(clusters[0].cooked, Matrix4::Identity(), {1.f, 1.f, 1.f, 1.f}, proxyMat, extracted);
    ASSERT_TRUE(extractStatus) << extractStatus.message;
    EXPECT_EQ(extracted.indices.size(), clusters[0].cooked.indexCount);
    EXPECT_EQ(extracted.positions.size(), clusters[0].cooked.vertexCount);
}
