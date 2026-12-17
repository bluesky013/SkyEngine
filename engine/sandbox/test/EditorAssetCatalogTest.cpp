#include "ReflectionTestEnvironment.h"
//
// Created on 2026/10/08.
//

#include <editor/core/asset/AssetCookService.h>
#include <editor/core/asset/AssetMutationService.h>
#include <editor/core/asset/AssetPreviewProvider.h>
#include <editor/core/asset/AssetThumbnailProvider.h>
#include <editor/core/asset/EditorAssetCatalog.h>
#include <editor/core/asset/EditorAssetEditor.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>

#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetCommon.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetEvent.h>
#include <framework/asset/AssetExecutor.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/asset/CookConfig.h>
#include <framework/asset/ProductCodec.h>
#include <framework/serialization/SerializationContext.h>

#include <core/file/FileSystem.h>
#include <core/type/TypeInfoObj.h>

#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

    // Reflected test settings (a single int member) mirroring a builder's cook settings.
    struct TestCookSettings {
        uint32_t maxSize = 0;
    };

    const auto *builderMetadata = sky::editor::test::AddReflectionEnvironment(
        [] { sky::SerializationContext::Get()->Register<TestCookSettings>("EditorTestCookSettings").Member<&TestCookSettings::maxSize>("maxSize"); });

    class TextBuilder : public sky::AssetBuilder {
    public:
        TextBuilder()
        {
        }

        const std::vector<std::string> &GetExtensions() const override
        {
            static const std::vector<std::string> exts{".txt"};
            return exts;
        }

        std::string_view QueryType(const std::string &ext) const override
        {
            return ext == ".txt" ? std::string_view("Text") : std::string_view{};
        }

        std::vector<std::pair<std::string, std::string>> DescribeSettings(const sky::ProductBundleKey &,
                                                                          const sky::BuildSettingsOverride &override) const override
        {
            const auto it = override.find("maxSize");
            return {{"maxSize", it != override.end() ? it->second : std::string("0")}};
        }

        const sky::TypeInfoRT *GetSettingsType() const override
        {
            return sky::TypeInfoObj<TestCookSettings>::Get()->RtInfo();
        }

        sky::Any MakeSettings(const sky::ProductBundleKey &, const sky::BuildSettingsOverride &override) const override
        {
            TestCookSettings settings;
            const auto       it = override.find("maxSize");
            if (it != override.end()) {
                settings.maxSize = static_cast<uint32_t>(std::strtoul(it->second.c_str(), nullptr, 10));
            }
            return sky::Any(settings);
        }

        sky::BuildSettingsOverride DiffSettings(const sky::ProductBundleKey &, const sky::Any &edited) const override
        {
            sky::BuildSettingsOverride out;
            const auto                *values = edited.GetAsConst<TestCookSettings>();
            if (values != nullptr && values->maxSize != 0) {
                out["maxSize"] = std::to_string(values->maxSize);
            }
            return out;
        }
    };

} // namespace

using namespace sky::editor;

namespace {
    class GeneratedSourceFileSystem final : public sky::NativeFileSystem {
    public:
        explicit GeneratedSourceFileSystem(const sky::FilePath &path) : NativeFileSystem(path)
        {
        }
        sky::FileOperationStatus ReplaceFileAtomic(const sky::FilePath &from, const sky::FilePath &to) const override
        {
            if ((failManifest && to.FileName() == "assets.jsonl") || (failRecipe && to.FileName() == "seal.recipe")) {
                return {sky::FileOperationError::IOError, "Injected atomic replacement failure"};
            }
            return NativeFileSystem::ReplaceFileAtomic(from, to);
        }
        bool failManifest = false;
        bool failRecipe   = false;
    };

    class GeneratedSourceSave : public testing::Test {
    protected:
        void SetUp() override
        {
            std::error_code error;
            root = std::filesystem::temp_directory_path(error) / ("sky-generated-save-" + sky::Uuid::Create().ToString());
            ASSERT_FALSE(error);
            ASSERT_TRUE(root.is_absolute());
            std::filesystem::create_directories(root, error);
            ASSERT_FALSE(error);
            filesystem = new GeneratedSourceFileSystem(sky::FilePath(root.string()));
            sky::AssetDataBase::Get()->Reset();
            sky::AssetDataBase::Get()->SetWorkSpaceFs(filesystem);
        }
        void TearDown() override
        {
            sky::AssetDataBase::Get()->Reset();
            sky::AssetDataBase::Get()->SetWorkSpaceFs({});
            filesystem = nullptr;
            std::error_code error;
            if (root.is_absolute() && root.filename().string().starts_with("sky-generated-save-")) {
                std::filesystem::remove_all(root, error);
            }
            EXPECT_FALSE(error);
        }
        std::string Read(const char *path) const
        {
            std::ifstream file(root / path, std::ios::binary);
            return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        }
        std::filesystem::path                      root;
        sky::CounterPtr<GeneratedSourceFileSystem> filesystem;
    };
} // namespace

TEST_F(GeneratedSourceSave, PersistsStableIdentityAndRefusesUnownedOrReadOnlyDestinations)
{
    auto     *service = AssetMutationService::Get();
    sky::Uuid owner;
    ASSERT_TRUE(service->SaveGeneratedSource("Project/seal.recipe", {}, "first", owner));
    ASSERT_TRUE(owner);
    EXPECT_EQ(Read("seal.recipe"), "first");
    EXPECT_NE(Read("assets.jsonl").find(owner.ToString()), std::string::npos);
    sky::Uuid updated;
    ASSERT_TRUE(service->SaveGeneratedSource("Project/seal.recipe", owner, "second", updated));
    EXPECT_EQ(updated, owner);
    const auto sentinel  = sky::Uuid::Create();
    auto       unchanged = sentinel;
    EXPECT_FALSE(service->SaveGeneratedSource("Project/seal.recipe", {}, "replace", unchanged));
    EXPECT_FALSE(service->SaveGeneratedSource("Project/seal.recipe", sky::Uuid::Create(), "replace", unchanged));
    EXPECT_FALSE(service->SaveGeneratedSource("Engine/seal.recipe", {}, "replace", unchanged));
    EXPECT_FALSE(service->SaveGeneratedSource("Project/../escape.recipe", {}, "replace", unchanged));
    EXPECT_EQ(unchanged, sentinel);
    EXPECT_EQ(Read("seal.recipe"), "second");
    sky::AssetDataBase::Get()->Reset();
    sky::AssetDataBase::Get()->SetWorkSpaceFs(filesystem);
    auto reopened = sky::AssetDataBase::Get()->RegisterAsset(sky::FilePath("seal.recipe"), false);
    ASSERT_TRUE(reopened);
    EXPECT_EQ(reopened->uuid, owner);
}

TEST_F(GeneratedSourceSave, AtomicReplacementFailurePreservesOldRecipeAndOutput)
{
    sky::Uuid owner;
    ASSERT_TRUE(AssetMutationService::Get()->SaveGeneratedSource("Project/seal.recipe", {}, "good", owner));
    filesystem->failRecipe = true;
    const auto sentinel    = sky::Uuid::Create();
    auto       unchanged   = sentinel;
    const auto status      = AssetMutationService::Get()->SaveGeneratedSource("Project/seal.recipe", owner, "bad", unchanged);
    EXPECT_EQ(status.error, sky::FileOperationError::IOError);
    EXPECT_EQ(unchanged, sentinel);
    EXPECT_EQ(Read("seal.recipe"), "good");
    EXPECT_EQ(sky::AssetDataBase::Get()->FindAsset(owner)->uuid, owner);
}

TEST_F(GeneratedSourceSave, ManifestFailurePreventsOverwriteAndRollsBackNewSource)
{
    sky::Uuid owner;
    ASSERT_TRUE(AssetMutationService::Get()->SaveGeneratedSource("Project/seal.recipe", {}, "good", owner));
    filesystem->failManifest = true;
    sky::Uuid output;
    EXPECT_FALSE(AssetMutationService::Get()->SaveGeneratedSource("Project/seal.recipe", owner, "bad", output));
    EXPECT_EQ(Read("seal.recipe"), "good");
    EXPECT_FALSE(output);
    EXPECT_FALSE(AssetMutationService::Get()->SaveGeneratedSource("Project/new.recipe", {}, "new", output));
    EXPECT_FALSE(output);
    EXPECT_FALSE(filesystem->FileExist(sky::FilePath("new.recipe")));
    EXPECT_FALSE(sky::AssetDataBase::Get()->FindAsset(sky::FilePath("new.recipe")));
}

TEST(EditorAssetCatalog, VpathTreeFromRegisteredSources)
{
    namespace fs = std::filesystem;

    const fs::path root = fs::path("catalog_test_tmp");
    fs::remove_all(root);
    fs::create_directories(root / "textures");
    fs::create_directories(root / "empty");
    {
        std::ofstream out(root / "a.txt");
        out << "hello";
    }
    {
        std::ofstream out(root / "textures" / "b.txt");
        out << "world";
    }
    {
        std::ofstream out(root / "note.unknown"); // unknown extension must not appear
        out << "x";
    }

    auto *manager = sky::AssetBuilderManager::Get();
    auto *builder = new TextBuilder();
    manager->RegisterBuilder(builder);

    sky::FileSystemPtr workSpace = new sky::NativeFileSystem(sky::FilePath(root.string()));
    auto              *db        = sky::AssetDataBase::Get();
    db->Reset();
    db->SetWorkSpaceFs(workSpace);
    EXPECT_TRUE(db->RebuildCacheFromScan().Succeeded());

    auto *catalog = EditorAssetCatalog::Get();
    auto  roots   = catalog->GetRoots();
    ASSERT_EQ(roots.size(), 1u);
    EXPECT_EQ(roots[0].path, "Project");
    EXPECT_TRUE(roots[0].writable);

    auto folder = catalog->ListFolder("Project");
    ASSERT_EQ(folder.folders.size(), 1u); // only "textures" (empty dirs not represented)
    EXPECT_EQ(folder.folders[0].name, "textures");
    ASSERT_EQ(folder.items.size(), 1u); // a.txt (assets.jsonl excluded)
    EXPECT_EQ(folder.items[0].name, "a.txt");
    EXPECT_EQ(folder.items[0].type, "Text");
    EXPECT_TRUE(folder.items[0].writable);

    auto sub = catalog->ListFolder("Project/textures");
    ASSERT_EQ(sub.items.size(), 1u);
    EXPECT_EQ(sub.items[0].name, "b.txt");

    // Lookup by UUID and type filter.
    const sky::Uuid id = folder.items[0].uuid;
    EditorAssetItem byId;
    EXPECT_TRUE(catalog->Find(id, byId));
    EXPECT_EQ(byId.path, "Project/a.txt");
    EXPECT_EQ(catalog->Gather("Text").size(), 2u);
    EXPECT_EQ(catalog->Gather("").size(), 2u);

    manager->UnRegisterBuilder(builder);
    db->Reset();
    db->SetWorkSpaceFs({});
    fs::remove_all(root);
}

TEST(EditorAssetCatalog, GeneratedSkinAppearsInPickerWithOwnerAndCannotBeEditedAsSource)
{
    std::error_code error;
    const auto      root = std::filesystem::temp_directory_path(error) / ("sky-generated-picker-" + sky::Uuid::Create().ToString());
    ASSERT_FALSE(error);
    sky::NativeFileSystemPtr filesystem = new sky::NativeFileSystem(sky::FilePath(root));
    ASSERT_TRUE(filesystem->WriteFileExclusive("character.model", std::array<uint8_t, 1>{1}));
    auto *database = sky::AssetDataBase::Get();
    database->Reset();
    database->SetWorkSpaceFs(filesystem);
    const auto source = database->RegisterAsset("character.model", false);
    ASSERT_NE(source, nullptr);
    sky::GeneratedAssetManifest                        generated;
    const std::array<sky::GeneratedAssetDescriptor, 1> children{{{"binding/body", "AuroraSkin"}}};
    ASSERT_TRUE(database->UpdateGeneratedProducts(source->uuid, children, {{"skin", "binding/body"}}, generated));
    auto *catalog = EditorAssetCatalog::Get();
    catalog->Refresh();
    const auto items = catalog->Gather("AuroraSkin");
    ASSERT_EQ(items.size(), 1U);
    EXPECT_EQ(items[0].uuid, generated.records[0].uuid);
    EXPECT_EQ(items[0].sourceOwner, source->uuid);
    EXPECT_TRUE(items[0].generated);
    EXPECT_FALSE(items[0].writable);
    std::string name;
    ASSERT_TRUE(catalog->GetName(items[0].uuid, name));
    EXPECT_EQ(name, "binding/body");
    EditorAssetItem selected;
    ASSERT_TRUE(catalog->Find(items[0].uuid, selected));
    EXPECT_EQ(selected.type, "AuroraSkin");
    ASSERT_TRUE(database->UpdateGeneratedProducts(source->uuid, {}, {}, generated));
    catalog->Refresh();
    EXPECT_TRUE(catalog->Gather("AuroraSkin").empty());
    EXPECT_FALSE(catalog->Find(items[0].uuid, selected));
    database->Reset();
    database->SetWorkSpaceFs({});
    catalog->Refresh();
    std::filesystem::remove_all(root, error);
    EXPECT_FALSE(error);
}

namespace {

    class FakeAssetEditor : public IEditorAssetEditor {
    public:
        std::string GetAssetType() const override
        {
            return "Text";
        }
        void Open(const sky::Uuid &uuid) override
        {
            lastOpened = uuid;
            opened     = true;
        }

        bool      opened = false;
        sky::Uuid lastOpened;
    };

    class FakeOverride : public IEditorAssetCatalog {
    public:
        std::vector<EditorAssetItem> Gather(const std::string &) const override
        {
            return {};
        }
        bool GetType(const sky::Uuid &, std::string &) const override
        {
            return false;
        }
        bool GetName(const sky::Uuid &, std::string &) const override
        {
            return false;
        }
    };

    class FakeThumbnailProvider : public IAssetThumbnailProvider {
    public:
        bool GetThumbnail(const sky::Uuid &, const std::string &type, std::string &outKey) override
        {
            if (type == "Text") {
                outKey = "thumb:Text";
                return true;
            }
            return false;
        }
    };

    class FakePreviewProvider : public IAssetPreviewProvider {
    public:
        bool GetPreview(const sky::Uuid &uuid, const std::string &type) override
        {
            lastType = type;
            lastUuid = uuid;
            return type == "Text";
        }
        std::string lastType;
        sky::Uuid   lastUuid;
    };

} // namespace

TEST(EditorAssetCatalog, CookStateTransitions)
{
    auto           *catalog = EditorAssetCatalog::Get();
    const sky::Uuid id      = sky::Uuid::Create();
    EXPECT_EQ(catalog->GetCookState(id), AssetCookState::NotCooked);

    catalog->OnBuildFinished(id, "common", true, "");
    EXPECT_EQ(catalog->GetCookState(id), AssetCookState::Ready);

    catalog->OnBuildFinished(id, "common", false, "boom");
    EXPECT_EQ(catalog->GetCookState(id), AssetCookState::Failed);
    std::string error;
    EXPECT_TRUE(catalog->GetCookError(id, error));
    EXPECT_EQ(error, "boom");
}

TEST(EditorAssetCatalog, CoalescedRefreshNotifiesOncePerFlush)
{
    auto           *catalog = EditorAssetCatalog::Get();
    const sky::Uuid id      = sky::Uuid::Create();

    int            refreshCount = 0;
    const uint32_t observer     = catalog->AddObserver([&refreshCount]() { ++refreshCount; });

    // Several completions in one frame only mark a pending refresh (no scan/notify each time).
    catalog->OnBuildFinished(id, "common", true, "");
    catalog->OnBuildFinished(id, "common", true, "");
    catalog->OnBuildFinished(id, "common", true, "");
    EXPECT_EQ(refreshCount, 0);

    // A single flush performs the rescan + notify once.
    catalog->FlushRefresh();
    EXPECT_EQ(refreshCount, 1);

    // Nothing pending -> no further notify.
    catalog->FlushRefresh();
    EXPECT_EQ(refreshCount, 1);

    catalog->RemoveObserver(observer);
}

TEST(EditorAssetCatalog, MutationPreservesIdentity)
{
    namespace fs = std::filesystem;

    const fs::path root = fs::path("catalog_mutation_tmp");
    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream out(root / "a.txt");
        out << "hello";
    }

    auto *manager = sky::AssetBuilderManager::Get();
    auto *builder = new TextBuilder();
    manager->RegisterBuilder(builder);

    sky::FileSystemPtr workSpace = new sky::NativeFileSystem(sky::FilePath(root.string()));
    auto              *db        = sky::AssetDataBase::Get();
    db->Reset();
    db->SetWorkSpaceFs(workSpace);
    EXPECT_TRUE(db->RebuildCacheFromScan().Succeeded());

    auto           *catalog = EditorAssetCatalog::Get();
    EditorAssetItem item;
    ASSERT_TRUE(catalog->FindByPath("Project/a.txt", item));
    const sky::Uuid original = item.uuid;

    // Move keeps the UUID.
    ASSERT_TRUE(AssetMutationService::Get()->Move("Project/a.txt", "Project/b.txt"));
    EditorAssetItem moved;
    ASSERT_TRUE(catalog->FindByPath("Project/b.txt", moved));
    EXPECT_EQ(moved.uuid, original);
    EXPECT_FALSE(catalog->FindByPath("Project/a.txt", item));

    // Duplicate assigns a new UUID.
    const sky::Uuid copy = AssetMutationService::Get()->Duplicate("Project/b.txt", "Project/c.txt");
    EXPECT_TRUE(static_cast<bool>(copy));
    EXPECT_NE(copy, original);
    EditorAssetItem duplicated;
    ASSERT_TRUE(catalog->FindByPath("Project/c.txt", duplicated));
    EXPECT_EQ(duplicated.uuid, copy);

    EXPECT_TRUE(AssetMutationService::Get()->Delete(original));
    EXPECT_FALSE(catalog->FindByPath("Project/b.txt", moved));
    EXPECT_FALSE(workSpace->FileExist("b.txt"));
    db->Reset();
    ASSERT_TRUE(db->RebuildCacheFromScan().Succeeded());
    EXPECT_FALSE(catalog->FindByPath("Project/b.txt", moved));
    EXPECT_FALSE(db->FindAsset(original));
    ASSERT_TRUE(catalog->FindByPath("Project/c.txt", duplicated));
    EXPECT_EQ(duplicated.uuid, copy);

    manager->UnRegisterBuilder(builder);
    db->Reset();
    db->SetWorkSpaceFs({});
    fs::remove_all(root);
}

TEST(EditorAssetCatalog, CookTargetsAndPerTargetState)
{
    namespace fs = std::filesystem;

    const fs::path root = fs::path("catalog_cook_tmp");
    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream out(root / "a.txt");
        out << "hello";
    }

    auto *manager = sky::AssetBuilderManager::Get();
    auto *builder = new TextBuilder();
    manager->RegisterBuilder(builder);

    sky::CookConfig cookConfig;
    cookConfig.Parse(R"({"bundles":["common","tex_pc"],"presets":{"windows":["common","tex_pc"]}})");
    cookConfig.SetActivePlatform("windows");
    manager->SetCookConfig(std::move(cookConfig));

    sky::FileSystemPtr workSpace = new sky::NativeFileSystem(sky::FilePath(root.string()));
    auto              *db        = sky::AssetDataBase::Get();
    db->Reset();
    db->SetWorkSpaceFs(workSpace);
    EXPECT_TRUE(db->RebuildCacheFromScan().Succeeded());

    auto *catalog = EditorAssetCatalog::Get();
    catalog->Refresh();
    EditorAssetItem item;
    ASSERT_TRUE(catalog->FindByPath("Project/a.txt", item));

    // Targets fall back to the active platform's preset bundles.
    const auto config = catalog->GetCookConfig(item.uuid);
    EXPECT_EQ(config.activePlatform, "windows");
    ASSERT_EQ(config.targets.size(), 2u);
    EXPECT_EQ(config.targets[0], "common");
    EXPECT_EQ(config.targets[1], "tex_pc");

    // Per-(uuid, bundle) state: common ready, tex_pc failed -> aggregate failed.
    catalog->OnBuildFinished(item.uuid, "common", true, "");
    catalog->OnBuildFinished(item.uuid, "tex_pc", false, "boom");

    EXPECT_EQ(catalog->GetCookState(item.uuid, "common"), AssetCookState::Ready);
    EXPECT_EQ(catalog->GetCookState(item.uuid, "tex_pc"), AssetCookState::Failed);
    EXPECT_EQ(catalog->GetCookState(item.uuid), AssetCookState::Failed);
    std::string error;
    EXPECT_TRUE(catalog->GetCookError(item.uuid, error));
    EXPECT_EQ(error, "boom");

    const auto infos = catalog->GetTargetInfos(item.uuid);
    ASSERT_EQ(infos.size(), 2u);
    EXPECT_EQ(infos[0].target, "common");
    EXPECT_EQ(infos[0].state, AssetCookState::Ready);
    EXPECT_EQ(infos[1].target, "tex_pc");
    EXPECT_EQ(infos[1].state, AssetCookState::Failed);

    manager->SetCookConfig(sky::CookConfig{});
    manager->UnRegisterBuilder(builder);
    db->Reset();
    db->SetWorkSpaceFs({});
    fs::remove_all(root);
}

TEST(EditorAssetCatalog, CrossDllSingletonIdentity)
{
    // GetEditorAssetCatalog() resolves to the environment-held singleton by default.
    EXPECT_EQ(GetEditorAssetCatalog(), static_cast<IEditorAssetCatalog *>(EditorAssetCatalog::Get()));
    EXPECT_EQ(EditorAssetCatalog::Get(), EditorAssetCatalog::Get());

    // The injectable override is honored and restored.
    FakeOverride overrideCatalog;
    SetEditorAssetCatalog(&overrideCatalog);
    EXPECT_EQ(GetEditorAssetCatalog(), static_cast<IEditorAssetCatalog *>(&overrideCatalog));
    SetEditorAssetCatalog(nullptr);
    EXPECT_EQ(GetEditorAssetCatalog(), static_cast<IEditorAssetCatalog *>(EditorAssetCatalog::Get()));
}

TEST(EditorAssetEditorRegistry, RegisterFindUnregister)
{
    FakeAssetEditor editor;
    auto           *registry = EditorAssetEditorRegistry::Get();
    EXPECT_EQ(registry->Find("Text"), nullptr);

    registry->Register(&editor);
    EXPECT_EQ(registry->Find("Text"), &editor);

    editor.Open(sky::Uuid{});
    EXPECT_TRUE(editor.opened);

    registry->Unregister(&editor);
    EXPECT_EQ(registry->Find("Text"), nullptr);
}

TEST(AssetThumbnailProviderRegistry, ProviderSeam)
{
    FakeThumbnailProvider provider;
    auto                 *registry = AssetThumbnailProviderRegistry::Get();
    EXPECT_EQ(registry->GetProvider(), nullptr);

    registry->SetProvider(&provider);
    std::string key;
    ASSERT_NE(registry->GetProvider(), nullptr);
    EXPECT_TRUE(registry->GetProvider()->GetThumbnail(sky::Uuid{}, "Text", key));
    EXPECT_EQ(key, "thumb:Text");
    EXPECT_FALSE(registry->GetProvider()->GetThumbnail(sky::Uuid{}, "Mesh", key));

    registry->SetProvider(nullptr);
}

TEST(AssetPreviewProviderRegistry, ProviderSeam)
{
    FakePreviewProvider provider;
    auto               *registry = AssetPreviewProviderRegistry::Get();
    EXPECT_EQ(registry->GetProvider(), nullptr);

    registry->SetProvider(&provider);
    ASSERT_NE(registry->GetProvider(), nullptr);
    EXPECT_TRUE(registry->GetProvider()->GetPreview(sky::Uuid{}, "Text"));
    EXPECT_EQ(provider.lastType, "Text");
    EXPECT_FALSE(registry->GetProvider()->GetPreview(sky::Uuid{}, "Mesh"));

    registry->SetProvider(nullptr);
}

TEST(EditorAssetCatalog, CookOverrideReadWrite)
{
    namespace fs = std::filesystem;

    const fs::path root = fs::path("catalog_override_tmp");
    fs::remove_all(root);
    fs::create_directories(root);
    {
        std::ofstream out(root / "a.txt");
        out << "hello";
    }

    auto *manager = sky::AssetBuilderManager::Get();
    auto *builder = new TextBuilder();
    manager->RegisterBuilder(builder);

    sky::CookConfig cookConfig;
    cookConfig.Parse(R"({"bundles":["common","tex_pc"],"presets":{"windows":["common","tex_pc"]}})");
    cookConfig.SetActivePlatform("windows");
    manager->SetCookConfig(std::move(cookConfig));

    sky::FileSystemPtr workSpace = new sky::NativeFileSystem(sky::FilePath(root.string()));
    auto              *db        = sky::AssetDataBase::Get();
    db->Reset();
    db->SetWorkSpaceFs(workSpace);
    EXPECT_TRUE(db->RebuildCacheFromScan().Succeeded());

    auto *catalog = EditorAssetCatalog::Get();
    catalog->Refresh();
    EditorAssetItem item;
    ASSERT_TRUE(catalog->FindByPath("Project/a.txt", item));

    // Reflected settings round-trip: effective object + preset baseline.
    auto settings = catalog->GetCookSettings(item.uuid, "tex_pc");
    ASSERT_TRUE(settings.IsValid());
    const auto *values = settings.object.GetAsConst<TestCookSettings>();
    ASSERT_NE(values, nullptr);
    EXPECT_EQ(values->maxSize, 0u); // no override yet -> default

    // Edit the reflected object and persist -> sparse override written.
    settings.object.GetAs<TestCookSettings>()->maxSize = 512;
    ASSERT_TRUE(catalog->ApplyCookSettings(item.uuid, "tex_pc", settings.object));
    EXPECT_NE(db->GetCookJson(item.uuid).find("maxSize"), std::string::npos);

    // Re-read reflects the override.
    settings = catalog->GetCookSettings(item.uuid, "tex_pc");
    ASSERT_TRUE(settings.IsValid());
    ASSERT_NE(settings.object.GetAsConst<TestCookSettings>(), nullptr);
    EXPECT_EQ(settings.object.GetAsConst<TestCookSettings>()->maxSize, 512u);

    // Effective display via GetTargetInfos reflects the override.
    bool foundOverride = false;
    for (const auto &info : catalog->GetTargetInfos(item.uuid)) {
        if (info.target != "tex_pc") {
            continue;
        }
        for (const auto &s : info.settings) {
            if (s.key == "maxSize") {
                foundOverride = (s.value == "512");
            }
        }
    }
    EXPECT_TRUE(foundOverride);

    // Persisted to the on-disk manifest.
    {
        std::ifstream     in(root / "assets.jsonl");
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        EXPECT_NE(text.find("maxSize"), std::string::npos);
    }

    // Reset (edit back to the preset default) removes the override key.
    settings                                           = catalog->GetCookSettings(item.uuid, "tex_pc");
    settings.object.GetAs<TestCookSettings>()->maxSize = 0;
    ASSERT_TRUE(catalog->ApplyCookSettings(item.uuid, "tex_pc", settings.object));
    EXPECT_EQ(db->GetCookJson(item.uuid).find("maxSize"), std::string::npos);

    manager->SetCookConfig(sky::CookConfig{});
    manager->UnRegisterBuilder(builder);
    db->Reset();
    db->SetWorkSpaceFs({});
    fs::remove_all(root);
}

TEST_F(GeneratedSourceSave, GenericCookRejectsSceneBackendsWithoutExportingAnImplicitRevision)
{
    auto *registry = SceneDocumentBackendRegistry::Get();
    ASSERT_TRUE(registry->Register(".scene-export-test", "SceneCookGateTest",
                                   [](const SceneDocumentOpenContext &) -> std::shared_ptr<SceneDocument> { return {}; }));
    auto                        *builders       = sky::AssetBuilderManager::Get();
    const auto                   previousConfig = builders->GetCookConfig();
    const std::array<uint8_t, 2> bytes{'{', '}'};
    for (const bool configured : {false, true}) {
        sky::CookConfig config;
        if (configured)
            EXPECT_TRUE(config.Parse(R"({"targets":{"test":{"bundle":"common"}}})"));
        builders->SetCookConfig(std::move(config));
        for (const bool all : {false, true}) {
            const std::string path    = std::string(configured ? "configured-" : "unconfigured-") + (all ? "all" : "one") + ".scene-export-test";
            const auto        created = sky::AssetDataBase::Get()->CreateAsset("workspace", sky::FilePath(path), bytes);
            EXPECT_TRUE(created) << created.Describe();
            if (!created)
                continue;
            if (all)
                AssetCookService::Get()->RequestCookAll();
            else
                AssetCookService::Get()->RequestCook(created.source->uuid);
            AssetCookService::Get()->Drain();
            EditorAssetItem item;
            EXPECT_TRUE(EditorAssetCatalog::Get()->Find(created.source->uuid, item));
            EXPECT_EQ(item.state, AssetCookState::Failed);
            EXPECT_NE(item.error.find("Scene source has no registered AssetBuilder"), std::string::npos);
            EXPECT_EQ(Read(path.c_str()), "{}");
        }
    }
    builders->SetCookConfig(previousConfig);
    EXPECT_TRUE(registry->Unregister(".scene-export-test", "SceneCookGateTest"));
}

TEST_F(GeneratedSourceSave, DestructorDisconnectsTrackedListeners)
{
    const sky::Uuid tracked = sky::Uuid::Create();
    {
        EditorAssetCatalog localCatalog;
        localCatalog.BeginCook(tracked, {"common"});
    }
    // Broadcasting after destruction must not dereference the destroyed BuildListener.
    sky::AssetBuildResult result{};
    result.uuid    = tracked;
    result.target  = "common";
    result.retCode = sky::AssetBuildRetCode::SKIPPED;
    sky::AssetEvent::BroadCast(tracked, &sky::IAssetEvent::OnAssetBuildFinished, result);
}

TEST_F(GeneratedSourceSave, TargetInfosChecksResolvedBundleAndSkippedIsReady)
{
    const auto created = sky::AssetDataBase::Get()->CreateAsset("workspace", sky::FilePath("bundle_check.t1"), {});
    ASSERT_TRUE(created);
    const sky::Uuid id = created.source->uuid;

    auto      *builders = sky::AssetBuilderManager::Get();
    const auto prevCfg  = builders->GetCookConfig();
    sky::CookConfig cfg;
    ASSERT_TRUE(cfg.Parse(R"({"targets":{"pc_target":{"bundle":"tex_pc_stage3"}}})"));
    builders->SetCookConfig(cfg);

    sky::NativeFileSystemPtr bundleFs = new sky::NativeFileSystem(sky::FilePath(root / "products_tex_pc_stage3"));
    sky::AssetManager::Get()->AddAssetProductBundle(new sky::AssetProductBundle(bundleFs, "tex_pc_stage3"));
    std::vector<uint8_t> encoded;
    const std::string    payload = "ok";
    ASSERT_TRUE(sky::ProductCodec::EncodePayload(id, "T1", {},
                                                 {reinterpret_cast<const uint8_t *>(payload.data()), payload.size()}, {}, false,
                                                 sky::CompressionMethod::LZ4, encoded));
    const auto rel = sky::ProductFilePath(id);
    const auto tmp = sky::FilePath(rel.GetStr() + ".tmp");
    ASSERT_TRUE(bundleFs->WriteFileExclusive(tmp, encoded));
    ASSERT_TRUE(bundleFs->ReplaceFileAtomic(tmp, rel));

    EditorAssetCatalog::Get()->BeginCook(id, {"pc_target"});
    sky::AssetBuildResult skipped{};
    skipped.uuid    = id;
    skipped.target  = "pc_target";
    skipped.retCode = sky::AssetBuildRetCode::SKIPPED;
    sky::AssetEvent::BroadCast(id, &sky::IAssetEvent::OnAssetBuildFinished, skipped);

    const auto infos = EditorAssetCatalog::Get()->GetTargetInfos(id);
    ASSERT_EQ(infos.size(), 1U);
    EXPECT_EQ(infos[0].target, "pc_target");
    EXPECT_TRUE(infos[0].hasProduct);
    EXPECT_EQ(infos[0].state, AssetCookState::Ready);

    builders->SetCookConfig(prevCfg);
}
