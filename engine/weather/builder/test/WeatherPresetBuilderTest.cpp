//
// Created on 2026/12/13.
//

#include <cstdint>
#include <filesystem>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProduct.h>
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <vector>
#include <weather/assets/WeatherPresetAsset.h>
#include <weather/builder/WeatherPresetBuilder.h>

#if __has_include(<weather/WeatherSession.h>)
    #error Weather builder must not depend on the simulation host.
#endif

using namespace sky;
using namespace sky::weather;

TEST(WeatherPresetBuilder, CooksLoadsRecooksAndRejectsInvalidSources)
{
    RegisterWeatherBuilder();
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-weather-builder-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    {
        NativeFileSystemPtr sourceFs = new NativeFileSystem(FilePath(root / "assets"));
        NativeFileSystemPtr products = new NativeFileSystem(FilePath(root / "products"));
        auto               *catalog  = AssetDataBase::Get();
        catalog->SetWorkSpaceFs(sourceFs);
        auto *manager = AssetManager::Get();
        manager->SetSourceCatalog(catalog);
        manager->AddAssetProductBundle(new HashedAssetBundle(products, "weather-tests"));

        const auto file  = sourceFs->CreateOrOpenFile("storm.wpreset");
        const auto write = [&](std::string_view text) {
            const auto stream = file->WriteAsArchive();
            ASSERT_TRUE(stream->SaveRaw(text.data(), text.size()));
            stream->Flush();
        };

        const auto cookSync = [](const Uuid &uuid) {
            AssetBuildResult result;
            AssetBuilderManager::Get()->RequestCook(uuid, "weather-tests", [&](const AssetBuildResult &r) { result = r; });
            AssetExecutor::Get()->WaitForAll();
            return result;
        };

        write(R"({"version":1,"state":{"temperature":278.5,"humidity":0.92,"wind":[-8.5,0.0,3.25],"rainRate":0.012,"snowRate":0.0,"cloudCoverage":0.95,"extinction":0.008}})");
        const auto info = catalog->RegisterAsset("storm.wpreset", false);
        ASSERT_NE(info, nullptr);
        const auto firstBuild = cookSync(info->uuid);
        ASSERT_EQ(firstBuild.retCode, AssetBuildRetCode::SUCCESS) << firstBuild.error;

        const auto productFile = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(productFile, nullptr);
        std::vector<uint8_t> firstBytes;
        ASSERT_TRUE(productFile->ReadBin(firstBytes));
        EXPECT_FALSE(firstBytes.empty());

        WeatherState loaded;
        std::string  loadError;
        ASSERT_TRUE(LoadWeatherPresetAsset(info->uuid, loaded, loadError)) << loadError;
        EXPECT_FLOAT_EQ(loaded.temperature, 278.5f);
        EXPECT_FLOAT_EQ(loaded.humidity, 0.92f);
        EXPECT_FLOAT_EQ(loaded.wind.x, -8.5f);
        EXPECT_FLOAT_EQ(loaded.wind.z, 3.25f);
        EXPECT_FLOAT_EQ(loaded.rainRate, 0.012f);
        EXPECT_FLOAT_EQ(loaded.cloudCoverage, 0.95f);
        EXPECT_FLOAT_EQ(loaded.extinction, 0.008f);

        // Recook with updated state changes binary bytes and sourceHash.
        write(R"({"version":1,"state":{"temperature":265.0,"humidity":0.85,"wind":[2.0,0.0,-4.0],"rainRate":0.0,"snowRate":0.006,"cloudCoverage":0.8,"extinction":0.004}})");
        const auto secondBuild = cookSync(info->uuid);
        ASSERT_EQ(secondBuild.retCode, AssetBuildRetCode::SUCCESS) << secondBuild.error;
        const auto updatedFile = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(updatedFile, nullptr);
        std::vector<uint8_t> secondBytes;
        ASSERT_TRUE(updatedFile->ReadBin(secondBytes));
        EXPECT_NE(secondBytes, firstBytes);

        // Invalid source (out-of-range humidity) must preserve the last valid product.
        write(R"({"version":1,"state":{"humidity":2.5}})");
        EXPECT_NE(cookSync(info->uuid).retCode, AssetBuildRetCode::SUCCESS);
        const auto preservedFile = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(preservedFile, nullptr);
        std::vector<uint8_t> afterInvalid;
        ASSERT_TRUE(preservedFile->ReadBin(afterInvalid));
        EXPECT_EQ(afterInvalid, secondBytes);

        // Unknown version also fails cleanly.
        write(R"({"version":99,"state":{"humidity":0.5}})");
        EXPECT_NE(cookSync(info->uuid).retCode, AssetBuildRetCode::SUCCESS);
        const auto afterVersion = products->OpenFile(ProductFilePath(info->uuid));
        ASSERT_NE(afterVersion, nullptr);
        std::vector<uint8_t> afterBadVersion;
        ASSERT_TRUE(afterVersion->ReadBin(afterBadVersion));
        EXPECT_EQ(afterBadVersion, secondBytes);

        catalog->Reset();
        manager->SetSourceCatalog(nullptr);
        AssetExecutor::Get()->WaitForAll();
    }
    std::filesystem::remove_all(root, error);
}
