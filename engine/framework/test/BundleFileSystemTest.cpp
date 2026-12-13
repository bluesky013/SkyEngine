//
// CreateBundleFileSystem: resource.meta / shader.meta discovery, validation, and mounting.
//

#include <framework/platform/BundleFileSystem.h>

#include <core/file/FileSystem.h>
#include <core/util/Uuid.h>

#include "PackageTestWriter.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace sky;

namespace {

    struct ScopedTempDir {
        std::filesystem::path root;
        ScopedTempDir()
            : root(std::filesystem::temp_directory_path() / ("sky_bundle_fs_test_" + Uuid::Create().ToString()))
        {
            std::filesystem::create_directories(root);
        }
        ~ScopedTempDir()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    };

    void WriteMeta(const std::filesystem::path &path, const std::string &json)
    {
        std::ofstream meta(path, std::ios::binary | std::ios::trunc);
        meta << json;
    }

} // namespace

TEST(BundleFileSystemTest, LooseFallbackWithoutMeta)
{
    ScopedTempDir tmp;
    FileSystemPtr base = new NativeFileSystem(FilePath(tmp.root.string()));
    FileSystemPtr fs   = CreateBundleFileSystem(base);
    ASSERT_NE(fs, nullptr);
    EXPECT_EQ(fs.Get(), base.Get());
}

TEST(BundleFileSystemTest, MountsMultiVolumePackage)
{
    ScopedTempDir tmp;
    const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 2);
    const uint64_t s2 = sky_test::WritePackageVolume(tmp.root / "resource002.pkg", "products/b.txt", "BBB", 2, 2);

    WriteMeta(tmp.root / "resource.meta",
              "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":2,"
              "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) +
              "},{\"file\":\"resource002.pkg\",\"size\":" + std::to_string(s2) + "}]}");

    FileSystemPtr base = new NativeFileSystem(FilePath(tmp.root.string()));
    FileSystemPtr fs   = CreateBundleFileSystem(base);
    ASSERT_NE(fs, nullptr);
    EXPECT_NE(fs.Get(), base.Get());

    ASSERT_TRUE(fs->FileExist(FilePath("configs/a.txt")));
    ASSERT_TRUE(fs->FileExist(FilePath("products/b.txt")));

    std::string text;
    const auto  first = fs->OpenFile(FilePath("configs/a.txt"));
    ASSERT_NE(first, nullptr);
    ASSERT_TRUE(first->ReadString(text));
    EXPECT_EQ(text, "AAA");

    const auto sub = fs->CreateSubSystem("products", false);
    ASSERT_NE(sub, nullptr);
    const auto second = sub->OpenFile(FilePath("b.txt"));
    ASSERT_NE(second, nullptr);
    ASSERT_TRUE(second->ReadString(text));
    EXPECT_EQ(text, "BBB");
}

TEST(BundleFileSystemTest, ReadsShaderProductsFromPkg)
{
    ScopedTempDir tmp;
    const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "products/shaders/distribution.json", "distribution", 1, 1);
    WriteMeta(tmp.root / "resource.meta",
              "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":1,"
              "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) + "}]}");

    FileSystemPtr fs = CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string()))));
    ASSERT_NE(fs, nullptr);

    const auto shaderRoot = fs->CreateSubSystem("products/shaders", false);
    ASSERT_NE(shaderRoot, nullptr);
    const auto file = shaderRoot->OpenFile(FilePath("distribution.json"));
    ASSERT_NE(file, nullptr);
    std::string text;
    ASSERT_TRUE(file->ReadString(text));
    EXPECT_EQ(text, "distribution");
}

TEST(BundleFileSystemTest, MountsResourceAndShaderGroups)
{
    ScopedTempDir tmp;
    const uint64_t r1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 1, 0x1111);
    const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "shader001.pkg", "products/shaders/distribution.json", "distribution", 1, 1, 0x2222);

    WriteMeta(tmp.root / "resource.meta",
              "{\"formatVersion\":1,\"packageId\":\"0000000000001111\",\"volumeCount\":1,"
              "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(r1) + "}]}");
    WriteMeta(tmp.root / "shader.meta",
              "{\"formatVersion\":1,\"packageId\":\"0000000000002222\",\"volumeCount\":1,"
              "\"volumes\":[{\"file\":\"shader001.pkg\",\"size\":" + std::to_string(s1) + "}]}");

    FileSystemPtr fs = CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string()))));
    ASSERT_NE(fs, nullptr);
    ASSERT_TRUE(fs->FileExist(FilePath("configs/a.txt")));

    const auto shaderRoot = fs->CreateSubSystem("products/shaders", false);
    ASSERT_NE(shaderRoot, nullptr);
    const auto file = shaderRoot->OpenFile(FilePath("distribution.json"));
    ASSERT_NE(file, nullptr);
    std::string text;
    ASSERT_TRUE(file->ReadString(text));
    EXPECT_EQ(text, "distribution");
}

TEST(BundleFileSystemTest, RejectsMissingOrInconsistentVolumesWithoutFallback)
{
    // Missing second volume.
    {
        ScopedTempDir  tmp;
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 2);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":2,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) +
                  "},{\"file\":\"resource002.pkg\",\"size\":100}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // volumeCount does not match volumes array length (partial manifest).
    {
        ScopedTempDir  tmp;
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 2);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":2,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Non-consecutive volumeIndex.
    {
        ScopedTempDir  tmp;
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 2);
        const uint64_t s2 = sky_test::WritePackageVolume(tmp.root / "resource002.pkg", "products/b.txt", "BBB", 1, 2);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":2,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) +
                  "},{\"file\":\"resource002.pkg\",\"size\":" + std::to_string(s2) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Mismatched packageId between manifest and volume.
    {
        ScopedTempDir  tmp;
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 1, 0x1234);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000009999\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Unsupported formatVersion or wrong declared volume size.
    {
        ScopedTempDir  tmp;
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 1);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":2,\"packageId\":\"0000000000001234\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);

        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(s1 + 1) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Duplicate logical path across volumes or across resource and shader groups.
    {
        ScopedTempDir  tmp;
        const uint64_t r1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/dup.txt", "1", 1, 1, 0x1111);
        const uint64_t s1 = sky_test::WritePackageVolume(tmp.root / "shader001.pkg", "configs/dup.txt", "2", 1, 1, 0x2222);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001111\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(r1) + "}]}");
        WriteMeta(tmp.root / "shader.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000002222\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"shader001.pkg\",\"size\":" + std::to_string(s1) + "}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Corrupt shader.meta fails the whole mount even when resource.meta is valid.
    {
        ScopedTempDir  tmp;
        const uint64_t r1 = sky_test::WritePackageVolume(tmp.root / "resource001.pkg", "configs/a.txt", "AAA", 1, 1);
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"resource001.pkg\",\"size\":" + std::to_string(r1) + "}]}");
        WriteMeta(tmp.root / "shader.meta", "{not json");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }

    // Path traversal in manifest volume filename.
    {
        ScopedTempDir tmp;
        WriteMeta(tmp.root / "resource.meta",
                  "{\"formatVersion\":1,\"packageId\":\"0000000000001234\",\"volumeCount\":1,"
                  "\"volumes\":[{\"file\":\"../escape.pkg\",\"size\":100}]}");
        EXPECT_EQ(CreateBundleFileSystem(FileSystemPtr(new NativeFileSystem(FilePath(tmp.root.string())))), nullptr);
    }
}
