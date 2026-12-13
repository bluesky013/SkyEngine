#include <content/assets/WorldAsset.h>
#include <filesystem>
#include <framework/application/ModuleManager.h>
#include <framework/asset/AssetIndexFile.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/IWorldAssetLoader.h>
#include <gtest/gtest.h>

using namespace sky;

#if defined(SKY_MODULE_STATIC)
extern "C" IModule *sky_module_create_Content_Metadata();
extern "C" IModule *sky_module_create_Content_World();
#endif

namespace {
    bool Configure(ModuleManager &manager, bool runtime)
    {
#if defined(SKY_MODULE_STATIC)
        if (!manager.AddStaticModule("Content.Metadata", [] { return std::unique_ptr<IModule>(sky_module_create_Content_Metadata()); }) ||
            !manager.AddStaticModule("Content.World", [] { return std::unique_ptr<IModule>(sky_module_create_Content_World()); }))
            return false;
#endif
        return manager.RegisterModule(runtime ? ModuleInfo{"Content.World", {"Content.Metadata"}} : ModuleInfo{"Content.Metadata", {}}) &&
               manager.TopoSort();
    }
} // namespace

TEST(ContentWorldModuleTest, MetadataDoesNotActivateWorldLoading)
{
    ASSERT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    ModuleManager manager;
    ASSERT_TRUE(Configure(manager, false));
    ASSERT_TRUE(manager.LoadModules({}));
    EXPECT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    EXPECT_NE(SerializationContext::Get()->FindType("WorldAssetData"), nullptr);
    EXPECT_NE(SerializationContext::Get()->FindType("CurveAssetData"), nullptr);
    EXPECT_NE(AssetManager::Get()->CreateBuildAsset(Uuid::Create(), Name("World")), nullptr);
    EXPECT_NE(AssetManager::Get()->CreateBuildAsset(Uuid::Create(), Name("Curve")), nullptr);
    EXPECT_TRUE(manager.UnLoadModules());
}

TEST(ContentWorldModuleTest, FailedCompetingSessionPreservesOwnerAndCanRetry)
{
    ASSERT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    ModuleManager first;
    ModuleManager second;
    ASSERT_TRUE(Configure(first, true));
    ASSERT_TRUE(Configure(second, true));
    ASSERT_TRUE(first.LoadModules({}));
    const auto *owner = Interface<IWorldAssetLoader>::Get()->GetApi();
    ASSERT_NE(owner, nullptr);
    const auto *metadata = SerializationContext::Get()->FindType("WorldAssetData");
    ASSERT_NE(metadata, nullptr);
    EXPECT_FALSE(second.LoadModules({}));
    EXPECT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), owner);
    EXPECT_TRUE(second.UnLoadModules());
    EXPECT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), owner);
    EXPECT_TRUE(first.UnLoadModules());
    EXPECT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    ASSERT_TRUE(second.LoadModules({}));
    EXPECT_NE(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    EXPECT_EQ(SerializationContext::Get()->FindType("WorldAssetData"), metadata);
    WorldPtr    world    = World::CreateWorld();
    const auto  previous = world;
    std::string error;
    EXPECT_FALSE(LoadWorldAsset("", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(second.UnLoadModules());
    EXPECT_EQ(Interface<IWorldAssetLoader>::Get()->GetApi(), nullptr);
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
}

TEST(ContentWorldModuleTest, ProductLoadingAndMalformedProductsPreserveThePreviousWorld)
{
    ModuleManager modules;
    ASSERT_TRUE(Configure(modules, true));
    ASSERT_TRUE(modules.LoadModules({}));
    struct Products {
        std::filesystem::path root;
        ~Products()
        {
            AssetExecutor::Get()->WaitForAll();
            EXPECT_TRUE(AssetManager::Get()->ResetRuntimeState());
            if (!root.empty()) {
                std::error_code error;
                std::filesystem::remove_all(root, error);
                EXPECT_FALSE(error);
            }
        }
    } cleanup;
    std::error_code filesystemError;
    const auto      temporary = std::filesystem::temp_directory_path(filesystemError);
    ASSERT_FALSE(filesystemError);
    cleanup.root                   = temporary / ("sky-content-world-" + Uuid::Create().ToString());
    NativeFileSystemPtr filesystem = new NativeFileSystem(FilePath(cleanup.root));
    auto               *manager    = AssetManager::Get();
    ASSERT_TRUE(manager->ResetRuntimeState());
    manager->AddAssetProductBundle(new HashedAssetBundle(filesystem, "content-world-test"));
    const auto id    = Uuid::Create();
    auto       asset = manager->CreateBuildAsset(id, Name("World"));
    ASSERT_TRUE(asset);
    ASSERT_TRUE(manager->SaveAsset(asset, "content-world-test"));
    asset.reset();
    AssetIndexFile index("path");
    index.Set({"worlds/main.world", id, {}});
    ASSERT_TRUE(AssetIndexFile::Save(filesystem, FilePath("product.index"), index));
    manager->RefreshProductIndex();
    WorldPtr    world;
    std::string error;
    ASSERT_TRUE(LoadWorldAsset("worlds/main.world", world, error)) << error;
    ASSERT_TRUE(world);
    const auto previous = world;
    AssetExecutor::Get()->WaitForAll();
    {
        const auto file = filesystem->CreateOrOpenFile(ProductFilePath(id));
        ASSERT_TRUE(file);
        const auto output = file->WriteAsArchive();
        ASSERT_TRUE(output);
        const uint32_t malformed = 0;
        ASSERT_TRUE(output->Save(malformed));
        output->Flush();
    }
    EXPECT_FALSE(LoadWorldAsset("worlds/main.world", world, error));
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(modules.UnLoadModules());
    EXPECT_EQ(world.Get(), previous.Get());
    EXPECT_TRUE(world->GetActors().empty());
}
