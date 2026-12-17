#include <content/assets/WorldAsset.h>
#include <content/builder/WorldBuilder.h>
#include <content/scene/SceneStage.h>
#include <core/file/FileSystem.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/world/SimpleRotateComponent.h>
#include <gtest/gtest.h>

#include <filesystem>

using namespace sky;
using namespace sky::builder;
using namespace sky::scene;
namespace fs = std::filesystem;

namespace {
    struct TempDir {
        fs::path path;
        TempDir()
        {
            path = fs::temp_directory_path() / ("sky_world_builder_test_" + Uuid::Create().ToString());
            fs::create_directories(path);
        }
        ~TempDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };
} // namespace

TEST(WorldBuilderTest, FiltersAuxiliaryLayersAndCollectsSublayersAndPrefabs)
{
    TempDir tmp;
    const fs::path assetsDir = tmp.path / "assets";
    fs::create_directories(assetsDir);

    const fs::path              prefabPath = assetsDir / "prefabs/prop.prefab.world";
    std::unique_ptr<SceneStage> prefabStage;
    ASSERT_TRUE(SceneStage::CreatePrefab(prefabPath.string(), "Prop", prefabStage));
    ASSERT_TRUE(prefabStage->SetComponentPresent("/Prop", "SimpleRotateComponent", true));
    ASSERT_TRUE(prefabStage->SetComponentField("/Prop", "SimpleRotateComponent", "Speed", SceneValue(6.5)));
    ASSERT_TRUE(prefabStage->Save());

    const fs::path              scenePath = assetsDir / "levels/arena.world";
    std::unique_ptr<SceneStage> stage;
    ASSERT_TRUE(SceneStage::Create(scenePath.string(), stage));
    std::string instPath;
    ASSERT_TRUE(stage->InstantiatePrefab("", "Prop_1", "../../../prefabs/prop.prefab.world", "/Prop", Uuid::Create(), instPath));
    ASSERT_TRUE(stage->Save());

    const FileSystemPtr assetsFs = new NativeFileSystem(FilePath(assetsDir.string()));
    WorldBuilder        builder;

    EXPECT_TRUE(builder.IsPrimarySource(assetsFs, FilePath("levels/arena.world")));
    EXPECT_FALSE(builder.IsPrimarySource(assetsFs, FilePath("levels/layers/arena/base.layer.world")));
    EXPECT_FALSE(builder.IsPrimarySource(assetsFs, FilePath("prefabs/prop.prefab.world")));

    std::vector<std::string> extras;
    ASSERT_TRUE(builder.CollectAdditionalInputFiles(assetsFs, FilePath("levels/arena.world"), extras));
    EXPECT_GE(extras.size(), 2u);

    bool foundBase   = false;
    bool foundPrefab = false;
    for (const auto &p : extras) {
        if (p.ends_with("base.layer.world")) {
            foundBase = true;
        }
        if (p.ends_with("prop.prefab.world")) {
            foundPrefab = true;
        }
    }
    EXPECT_TRUE(foundBase);
    EXPECT_TRUE(foundPrefab);
}
