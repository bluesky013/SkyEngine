//
// End-to-end Aurora cook tests for .skymesh (AuroraProceduralMeshBuilder) and .mati (AuroraMaterialInstanceBuilder).
//

#include <aurora/adaptor/assets/ImageAsset.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/cook/material/AuroraMaterialInstanceBuilder.h>
#include <aurora/cook/mesh/AuroraProceduralMeshBuilder.h>
#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

using namespace sky;
using namespace sky::aurora;
using namespace sky::aurora::cook;

namespace {

    struct TempCookDir {
        std::filesystem::path root;

        explicit TempCookDir(const char *tag)
        {
            root = std::filesystem::temp_directory_path() /
                   ("sky_proc_cook_" + std::string(tag) + "_" + Uuid::Create().ToString());
            std::filesystem::create_directories(root / "source");
            std::filesystem::create_directories(root / "products");
        }

        ~TempCookDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    void WriteTextFile(const std::filesystem::path &path, const std::string &text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.is_open());
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }

} // namespace

TEST(ProceduralMeshCookTest, CooksSkyMeshRecipeIntoAuroraMeshProduct)
{
    TempCookDir temp("skymesh");

    const Uuid matWood  = Uuid::Create();
    const Uuid matMetal = Uuid::Create();

    const std::string recipe = std::string(R"({
      "version": 1,
      "pivot": "bottom_center",
      "optimize": true,
      "materials": [
        { "name": "wood", "assetUuid": ")") + matWood.ToString() + R"(" },
        { "name": "metal", "assetUuid": ")" + matMetal.ToString() + R"(" }
      ],
      "nodes": [
        { "id": "seat", "op": "box", "size": [0.5, 0.05, 0.5], "transform": { "translation": [0, 0.45, 0] }, "material": "wood" },
        { "id": "post", "op": "cylinder", "radius": 0.04, "height": 0.45, "segments": 12, "transform": { "translation": [0, 0.225, 0] }, "material": "metal" }
      ]
    })";

    WriteTextFile(temp.root / "source" / "stool.skymesh", recipe);

    FileSystemPtr srcFs  = new NativeFileSystem(temp.root / "source");
    FileSystemPtr prodFs = new NativeFileSystem(temp.root / "products");

    auto *manager = AssetManager::Get();
    manager->RegisterAssetHandler<Mesh>();
    manager->RegisterAssetHandler<Material>();
    manager->AddAssetProductBundle(new HashedAssetBundle(prodFs, "proc_mesh_test"));

    // Publish stub material products so AssetManager::LoadAsset resolves dependencies cleanly.
    for (const Uuid &matId : {matWood, matMetal}) {
        const auto mat = std::static_pointer_cast<Asset<Material>>(manager->CreateBuildAsset(matId, Name("AuroraMaterial")));
        ASSERT_NE(mat, nullptr);
        ASSERT_TRUE(manager->SaveAsset(mat, "proc_mesh_test"));
    }

    AssetBuildRequest req;
    req.file            = srcFs->OpenFile(FilePath("stool.skymesh"));
    req.assetInfo       = new AssetSourceInfo();
    req.assetInfo->uuid = Uuid::Create();
    req.assetInfo->path = FilePath("stool.skymesh");
    req.assetInfo->ext  = ".skymesh";
    req.target          = "proc_mesh_test";
    req.bundle          = "proc_mesh_test";
    ASSERT_NE(req.file, nullptr);

    AuroraProceduralMeshBuilder builder;
    EXPECT_EQ(builder.QueryType(".skymesh"), AssetTraits<Mesh>::ASSET_TYPE);

    AssetBuildResult res;
    builder.Request(req, res);
    ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;

    ASSERT_EQ(req.assetInfo->dependencies.size(), 2u);
    EXPECT_EQ(req.assetInfo->dependencies[0], matWood);
    EXPECT_EQ(req.assetInfo->dependencies[1], matMetal);

    const auto loaded = manager->LoadAsset<Mesh>(req.assetInfo->uuid);
    ASSERT_NE(loaded, nullptr);
    loaded->BlockUntilLoaded();
    ASSERT_TRUE(loaded->IsLoaded());
    const auto &data = loaded->Data();
    EXPECT_EQ(data.version, MeshAssetData::CURRENT_VERSION);
    ASSERT_EQ(data.subMeshes.size(), 2u);
    EXPECT_EQ(data.subMeshes[0].materialIndex, 0u);
    EXPECT_EQ(data.subMeshes[1].materialIndex, 1u);
    ASSERT_EQ(data.materials.size(), 2u);
    EXPECT_EQ(data.materials[0], matWood);
    EXPECT_EQ(data.materials[1], matMetal);
    EXPECT_GT(data.vertexCount, 0u);
    EXPECT_GT(data.indexCount, 0u);
    EXPECT_GT(data.vertexSize, 0u);
    EXPECT_GT(data.indexSize, 0u);
    EXPECT_NEAR(data.bounds.center.y - data.bounds.extent.y, 0.0f, 1e-4f);
    EXPECT_NEAR(data.bounds.center.y + data.bounds.extent.y, 0.475f, 1e-3f);
}

TEST(ProceduralMeshCookTest, RejectsInvalidRecipeAndBadMaterialUuid)
{
    TempCookDir   temp("invalid");
    FileSystemPtr srcFs = new NativeFileSystem(temp.root / "source");

    AuroraProceduralMeshBuilder builder;

    WriteTextFile(temp.root / "source" / "bad.skymesh", "{bad json");
    AssetBuildRequest req;
    req.file            = srcFs->OpenFile(FilePath("bad.skymesh"));
    req.assetInfo       = new AssetSourceInfo();
    req.assetInfo->uuid = Uuid::Create();
    req.assetInfo->path = FilePath("bad.skymesh");
    req.assetInfo->ext  = ".skymesh";
    req.bundle          = "common";

    AssetBuildResult res;
    builder.Request(req, res);
    EXPECT_EQ(res.retCode, AssetBuildRetCode::FAILED);
    EXPECT_FALSE(res.error.empty());

    WriteTextFile(temp.root / "source" / "badmat.skymesh",
                  R"({"version":1,"materials":[{"name":"m","assetUuid":"not-a-uuid"}],"nodes":[{"op":"box","material":"m"}]})");
    req.file = srcFs->OpenFile(FilePath("badmat.skymesh"));
    builder.Request(req, res);
    EXPECT_EQ(res.retCode, AssetBuildRetCode::FAILED);
    EXPECT_NE(res.error.find("assetUuid"), std::string::npos);
}

TEST(ProceduralMeshCookTest, CooksMaterialInstanceWireSchemaEmittedByMcp)
{
    TempCookDir temp("mati");

    const Uuid parentMat = Uuid::Create();
    const Uuid albedoTex = Uuid::Create();

    // Matches the exact JSON emitted by MCP material_create_instance.
    const std::string matiJson = std::string(R"({
      "material": ")") + parentMat.ToString() + R"(",
      "properties": [
        { "name": "baseColor", "type": 3, "value": { "index": 3, "value": [0.8, 0.2, 0.1, 1.0] } },
        { "name": "roughness", "type": 0, "value": { "index": 0, "value": 0.35 } },
        { "name": "albedoMap", "type": 5, "value": { "index": 8, "value": ")" + albedoTex.ToString() + R"(" } }
      ]
    })";

    WriteTextFile(temp.root / "source" / "red_plastic.mati", matiJson);
    FileSystemPtr srcFs  = new NativeFileSystem(temp.root / "source");
    FileSystemPtr prodFs = new NativeFileSystem(temp.root / "products");

    auto *manager = AssetManager::Get();
    manager->RegisterAssetHandler<Material>();
    manager->RegisterAssetHandler<Texture>();
    manager->RegisterAssetHandler<MaterialInstance>();
    manager->AddAssetProductBundle(new HashedAssetBundle(prodFs, "proc_mati_test"));

    const auto mat = std::static_pointer_cast<Asset<Material>>(manager->CreateBuildAsset(parentMat, Name("AuroraMaterial")));
    const auto tex = std::static_pointer_cast<Asset<Texture>>(manager->CreateBuildAsset(albedoTex, Name("AuroraTexture")));
    ASSERT_NE(mat, nullptr);
    ASSERT_NE(tex, nullptr);
    tex->Data().format   = PixelFormat::RGBA8_UNORM;
    tex->Data().width    = 1;
    tex->Data().height   = 1;
    tex->Data().slices   = {{0u, 4u, 0u, 0u, 0u}};
    tex->Data().dataSize = 4u;
    const uint8_t whitePixel[4] = {255u, 255u, 255u, 255u};
    tex->AddBulk(whitePixel, sizeof(whitePixel));
    ASSERT_TRUE(manager->SaveAsset(mat, "proc_mati_test"));
    ASSERT_TRUE(manager->SaveAsset(tex, "proc_mati_test"));

    AssetBuildRequest req;
    req.file            = srcFs->OpenFile(FilePath("red_plastic.mati"));
    req.assetInfo       = new AssetSourceInfo();
    req.assetInfo->uuid = Uuid::Create();
    req.assetInfo->path = FilePath("red_plastic.mati");
    req.assetInfo->ext  = ".mati";
    req.target          = "proc_mati_test";
    req.bundle          = "proc_mati_test";

    AuroraMaterialInstanceBuilder builder;
    AssetBuildResult              res;
    builder.Request(req, res);
    ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;

    const auto loaded = manager->LoadAsset<MaterialInstance>(req.assetInfo->uuid);
    ASSERT_NE(loaded, nullptr);
    loaded->BlockUntilLoaded();
    ASSERT_TRUE(loaded->IsLoaded());
    const auto &data = loaded->Data();
    EXPECT_EQ(data.material, parentMat);
    ASSERT_EQ(data.valueOverrides.size(), 2u);
    ASSERT_EQ(data.textureOverrides.size(), 1u);
    EXPECT_EQ(data.valueOverrides[0].name, "baseColor");
    EXPECT_EQ(data.valueOverrides[1].name, "roughness");
    EXPECT_EQ(data.textureOverrides[0].name, "albedoMap");
    EXPECT_EQ(data.textureOverrides[0].texture, albedoTex);
}
