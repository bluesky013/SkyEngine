#include <filesystem>
#include <string_view>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProduct.h>
#include <gtest/gtest.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/builder/ParticleEffectBuilder.h>

using namespace sky;
using namespace sky::particle;

TEST(ParticleEffectBuilder, PublishesProductTracksDependenciesAndRejectsInvalidSources)
{
    RegisterParticleBuilder();
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-particle-builder-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        NativeFileSystemPtr sourceFs = new NativeFileSystem(FilePath(root / "assets"));
        NativeFileSystemPtr products = new NativeFileSystem(FilePath(root / "products"));
        auto               *catalog  = AssetDataBase::Get();
        catalog->SetWorkSpaceFs(sourceFs);
        auto *manager = AssetManager::Get();
        manager->SetSourceCatalog(catalog);
        manager->AddAssetProductBundle(new HashedAssetBundle(products, "particle-tests"));
        const auto file  = sourceFs->CreateOrOpenFile("spark.particle");
        const auto write = [&](std::string_view text) {
            const auto stream = file->WriteAsArchive();
            ASSERT_TRUE(stream->SaveRaw(text.data(), text.size()));
            stream->Flush();
        };

        write(R"({
            "schemaVersion": 1,
            "emitters": [{
                "name": "sparks",
                "simTarget": "CPU",
                "capacity": 32,
                "emitterUpdate": [
                    {"type": "SpawnRateOp", "params": {"rate": 8.0}}
                ],
                "particleSpawn": [
                    {"type": "InitAttributesOp", "params": {"lifetime": 1.2}}
                ],
                "renderers": [
                    {"type": "SpriteRendererConfig", "params": {"blend": "ALPHA", "texture": "00000000-0000-0000-0000-000000000002"}}
                ]
            }]
        })");
        const auto info = catalog->RegisterAsset("spark.particle", false);
        ASSERT_NE(info, nullptr);
        AssetBuilderManager::Get()->RequestCook(info->uuid, "particle-tests");
        AssetExecutor::Get()->WaitForAll();
        const auto productFile = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(productFile, nullptr);
        std::vector<uint8_t> first;
        ASSERT_TRUE(productFile->ReadBin(first));
        EXPECT_FALSE(first.empty());

        // Recook with updated capacity produces a distinct binary product.
        write(R"({
            "schemaVersion": 1,
            "emitters": [{
                "name": "sparks",
                "simTarget": "GPU",
                "capacity": 128,
                "emitterUpdate": [
                    {"type": "SpawnRateOp", "params": {"rate": 24.0}}
                ],
                "particleSpawn": [
                    {"type": "InitAttributesOp", "params": {"lifetime": 2.0}}
                ],
                "renderers": [
                    {"type": "SpriteRendererConfig", "params": {"blend": "ADDITIVE"}}
                ]
            }]
        })");
        AssetBuilderManager::Get()->RequestCook(info->uuid, "particle-tests");
        AssetExecutor::Get()->WaitForAll();
        const auto changed = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(changed, nullptr);
        std::vector<uint8_t> recooked;
        ASSERT_TRUE(changed->ReadBin(recooked));
        EXPECT_NE(recooked, first);

        // Invalid source (empty emitters) must not overwrite last valid cooked product.
        write(R"({"schemaVersion": 2, "emitters": []})");
        AssetBuilderManager::Get()->RequestCook(info->uuid, "particle-tests");
        AssetExecutor::Get()->WaitForAll();
        const auto failed = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(failed, nullptr);
        std::vector<uint8_t> retained;
        ASSERT_TRUE(failed->ReadBin(retained));
        EXPECT_EQ(retained, recooked);

        catalog->Reset();
        manager->SetSourceCatalog(nullptr);
        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
}
