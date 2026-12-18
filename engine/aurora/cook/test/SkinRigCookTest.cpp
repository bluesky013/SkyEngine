#include <animation/assets/SkeletonAsset.h>
#include <animation/assets/SkinRigRecipe.h>
#include <animation/authoring/ClipAuthoring.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MeshAsset.h>
#include <aurora/adaptor/assets/SkinAsset.h>
#include <aurora/cook/mesh/AuroraSkinRigBuilder.h>
#include <core/file/FileSystem.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace sky;
using namespace sky::animation;
using namespace sky::aurora;
using namespace sky::aurora::cook;

namespace {

    void WriteText(const std::filesystem::path &path, const std::string &text)
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(out.is_open());
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }

} // namespace

TEST(SkinRigCookTest, CooksSkyMeshAndHumanoidSkeletonIntoMeshAndSkinProducts)
{
    const auto root = std::filesystem::temp_directory_path() / ("sky_skinrig_cook_" + Uuid::Create().ToString());
    std::filesystem::create_directories(root / "source");
    std::filesystem::create_directories(root / "products");

    {
        // 1. Publish a stub Material product and write a procedural `.skymesh` character.
        const Uuid matId = Uuid::Create();
        const std::string skymeshJson = std::string(R"({
            "version": 1,
            "pivot": "bottom_center",
            "optimize": false,
            "materials": [{ "name": "default", "assetUuid": ")") + matId.ToString() + R"(" }],
            "nodes": [
                { "id": "torso", "boneTag": "Spine", "material": "default", "op": "box", "size": [0.32, 0.55, 0.22], "transform": { "translation": [0, 1.15, 0] } },
                { "id": "head_part", "boneTag": "Head", "material": "default", "op": "sphere", "radius": 0.12, "transform": { "translation": [0, 1.60, 0] } },
                { "id": "leg_l", "boneTag": "LeftUpperLeg", "material": "default", "op": "cylinder", "radius": 0.06, "height": 0.85, "transform": { "translation": [-0.11, 0.425, 0] } },
                { "id": "leg_r", "boneTag": "RightUpperLeg", "material": "default", "op": "cylinder", "radius": 0.06, "height": 0.85, "transform": { "translation": [0.11, 0.425, 0] } }
            ]
        })";
        WriteText(root / "source" / "hero.skymesh", skymeshJson);

        // 2. Write humanoid `.skeleton`.
        const SkeletonData skelData = BuildHumanoidSkeletonPreset(1.75f, true);
        std::string        skelJson;
        ASSERT_TRUE(WriteSkeletonSource(skelData, skelJson));
        WriteText(root / "source" / "hero.skeleton", skelJson);

        NativeFileSystemPtr srcFs  = new NativeFileSystem(FilePath(root / "source"));
        NativeFileSystemPtr prodFs = new NativeFileSystem(FilePath(root / "products"));

        auto *catalog = AssetDataBase::Get();
        catalog->SetWorkSpaceFs(srcFs);
        auto *manager = AssetManager::Get();
        manager->SetSourceCatalog(catalog);
        const std::string bundle = "skinrig_test_" + Uuid::Create().ToString();
        manager->AddAssetProductBundle(new HashedAssetBundle(prodFs, bundle));
        {
            const auto mat = std::static_pointer_cast<Asset<Material>>(manager->CreateBuildAsset(matId, Name("AuroraMaterial")));
            ASSERT_NE(mat, nullptr);
            ASSERT_TRUE(manager->SaveAsset(mat, bundle));
        }

        const auto meshInfo = catalog->RegisterAsset("hero.skymesh", false);
        const auto skelInfo = catalog->RegisterAsset("hero.skeleton", false);
        ASSERT_NE(meshInfo, nullptr);
        ASSERT_NE(skelInfo, nullptr);

        // 3. Write `.skinrig` binding the procedural mesh to the humanoid skeleton.
        SkinRigRecipeData recipe;
        recipe.sourceMesh          = meshInfo->uuid;
        recipe.skeleton            = skelInfo->uuid;
        recipe.solverMode          = "geodesic_voxel";
        recipe.defaultRadius       = 0.16f;
        recipe.smoothingIterations = 2;
        recipe.mirrorX             = true;
        std::string rigJson;
        ASSERT_TRUE(WriteSkinRigRecipe(recipe, rigJson));
        WriteText(root / "source" / "hero.skinrig", rigJson);

        const auto rigInfo = catalog->RegisterAsset("hero.skinrig", false);
        ASSERT_NE(rigInfo, nullptr);

        AssetBuildRequest req;
        req.file      = srcFs->OpenFile("hero.skinrig");
        req.assetInfo = rigInfo;
        req.bundle = req.target = bundle;

        AuroraSkinRigBuilder builder;
        AssetBuildResult     res{};
        EXPECT_EQ(builder.QueryType(".skinrig"), "AuroraMesh");
        builder.Request(req, res);
        ASSERT_EQ(res.retCode, AssetBuildRetCode::SUCCESS) << res.error;

        // Primary product is AuroraMesh; generated child product is AuroraSkin.
        const auto meshAsset = manager->LoadAsset<Mesh>(rigInfo->uuid);
        ASSERT_NE(meshAsset, nullptr);
        meshAsset->BlockUntilLoaded();
        ASSERT_TRUE(meshAsset->IsLoaded());

        bool foundSkin = false;
        catalog->ForEachGenerated([&](const GeneratedAssetRecord &gen) {
            if (gen.owner == rigInfo->uuid && gen.active && gen.type == "AuroraSkin") {
                foundSkin            = true;
                const auto skinAsset = manager->LoadAsset<Skin>(gen.uuid);
                ASSERT_NE(skinAsset, nullptr);
                skinAsset->BlockUntilLoaded();
                ASSERT_TRUE(skinAsset->IsLoaded());
                EXPECT_EQ(skinAsset->Data().binding.binds.size(), skelData.boneData.size());
            }
        });
        EXPECT_TRUE(foundSkin);

        AssetExecutor::Get()->WaitForAll();
        catalog->Reset();
        manager->SetSourceCatalog(nullptr);
    }

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}
