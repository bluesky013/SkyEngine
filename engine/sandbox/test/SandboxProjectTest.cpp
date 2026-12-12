#include "SceneStructureTestDocument.h"
#include "TestTypes.h"
#include <content/editor/WorldConfigPanel.h>
#include <content/editor/WorldDocument.h>
#include <content/editor/WorldEditorState.h>
#include <editor/core/EditorCore.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/document/SceneDocumentBackendRegistry.h>
#include <editor/core/extension/EditorActionRegistry.h>
#include <editor/core/property/ReflectedForm.h>
#include <editor/sandbox/SandboxModule.h>

#include <cstdlib>
#include <filesystem>
#include <framework/asset/AssetDataBase.h>
#include <framework/platform/PlatformBase.h>
#include <framework/world/SimpleRotateComponent.h>
#include <framework/world/TransformComponent.h>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <thread>

namespace sky::editor {
    class SandboxProjectTestAccess {
    public:
        static void PrepareCreation(SandboxModule &module)
        {
            module.hubMode       = false;
            module.worldDocument = std::make_unique<WorldDocument>("", WorldDocument::Access::LEGACY_EDITABLE);
            module.worldEditor   = std::make_unique<WorldEditorState>(module.selection);
            module.worldEditor->Bind(module.worldDocument.get());
        }
        static void PrepareSource(SandboxModule &module, const std::shared_ptr<SceneDocument> &document)
        {
            module.hubMode       = false;
            module.worldDocument = document;
            module.worldEditor   = std::make_unique<WorldEditorState>(module.selection);
            module.viewportController =
                std::make_shared<ViewportController>(module.selection, EditorCore::GetCommandService(), EditorCore::GetPropertyChanges());
            module.worldEditor->SetStructureDispatcher([&module](const SceneStructureRequest &request) { return module.QueueStructure(request); });
            EditorCore::GetCommandService().SetHistoryDispatcher([&module](bool redo) {
                return module.QueueHistory(redo ? SandboxModule::SceneActionKind::REDO : SandboxModule::SceneActionKind::UNDO);
            });
            EditorCore::GetCommandService().SetExecutionDispatcher([&module](UndoCommandPtr command, CommandService::CompletionCallback completion) {
                return module.QueuePropertyCommand(std::move(command), std::move(completion));
            });
            module.BindWorldEditor(document.get());
            module.playSession.SetWorldFactory(
                [&module]() { return module.worldDocument ? module.worldDocument->CreatePlayWorld() : sky::WorldPtr{}; });
        }
        static void CancelRequests(SandboxModule &module)
        {
            module.CancelSceneActions();
        }
        static void RefreshOpinions(SandboxModule &module)
        {
            module.RefreshOpinionActions();
        }
        static bool RequestComponent(SandboxModule &module, const Uuid &type, bool add)
        {
            return add ? module.worldEditor->RequestAddComponent(type) : module.worldEditor->RequestRemoveComponent(type);
        }
        static void Select(SandboxModule &module, const Uuid &id)
        {
            module.selection.SetSelection({{SelectionType::ENTITY, id}});
        }
        static bool QueueClearHistory(SandboxModule &module)
        {
            return module.QueueHistory(SandboxModule::SceneActionKind::CLEAR_HISTORY);
        }
        static void RefreshCreation(SandboxModule &module)
        {
            module.RefreshActorCreationActions();
        }
        static size_t ActorCount(const SandboxModule &module)
        {
            return module.worldDocument->GetWorld()->GetActors().size();
        }
        static void Bind(SandboxModule &module, ProjectManagerView &view)
        {
            module.hubMode = true;
            module.hubView = &view;
        }
        static void Create(SandboxModule &module, const std::string &path)
        {
            FileBrowserResult result;
            result.accepted  = true;
            result.directory = true;
            result.path      = path;
            module.OnFileBrowserResult(result);
        }
        static void
        Start(SandboxModule &module, sky::ProcessDesc desc, const std::string &path, std::chrono::milliseconds timeout = std::chrono::seconds(5))
        {
            module.StartProjectCreation(std::move(desc), path, timeout);
        }
        static void Poll(SandboxModule &module)
        {
            module.PollProjectCreation();
        }
        static bool Pending(const SandboxModule &module)
        {
            return module.projectCreation.valid();
        }
        static void Open(SandboxModule &module, const std::string &path)
        {
            module.OpenProject(path);
        }
        static bool HasHub(const SandboxModule &module, const ProjectManagerView &view)
        {
            return module.hubMode && module.hubView == &view && !module.shell.IsBuilt();
        }
        static bool Locked(const SandboxModule &module)
        {
            return module.projectLock.IsLocked();
        }
        static bool SetProject(SandboxModule &module, const std::string &path)
        {
            module.hubMode = false;
            return module.project.Read(path);
        }
        static void OpenScene(SandboxModule &module, const std::string &path)
        {
            module.OpenWorldPath(path);
        }
        static void OpenAsset(SandboxModule &module, const sky::Uuid &id)
        {
            module.OpenAssetById(id);
        }
        static void CloseScene(SandboxModule &module)
        {
            module.CloseWorld();
        }
        static void CreateScene(SandboxModule &module, const std::string &path, const std::string &legacy = {})
        {
            module.CreateScene(path, legacy);
        }
        static void QueueOpen(SandboxModule &module, const std::string &path)
        {
            module.QueueSceneAction(SandboxModule::SceneActionKind::OPEN, path);
        }
        static void QueueSave(SandboxModule &module)
        {
            module.QueueSceneAction(SandboxModule::SceneActionKind::SAVE);
        }
        static void QueuePlay(SandboxModule &module)
        {
            module.QueueSceneAction(SandboxModule::SceneActionKind::PLAY);
        }
        static void ObserveTitle(SandboxModule &module, std::function<void(const std::string &)> callback)
        {
            module.shell.SetTitleHandler(std::move(callback));
            module.RefreshDocumentInfo();
        }
        static void StopPlay(SandboxModule &module)
        {
            module.StopPlay();
        }
        static ViewportController &Viewport(SandboxModule &module)
        {
            return *module.viewportController;
        }
        static void Drain(SandboxModule &module)
        {
            module.DrainSceneActions();
        }
        static size_t QueuedSceneActions(const SandboxModule &module)
        {
            return module.pendingSceneActions.size();
        }
        static const std::string &Error(const SandboxModule &module)
        {
            return module.sceneStatus;
        }
        static std::shared_ptr<SceneDocument> Document(const SandboxModule &module)
        {
            return module.worldDocument;
        }
    };
} // namespace sky::editor

namespace {
    namespace fs = std::filesystem;
    using namespace sky::editor;
    using namespace std::chrono_literals;

    void SetEnvironment(const char *name, const char *value)
    {
#if defined(_WIN32)
        _putenv_s(name, value == nullptr ? "" : value);
#else
        if (value) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
#endif
    }

    struct ScopedEnvironment {
        std::string name;
        std::string previous;
        bool        existed;
        ScopedEnvironment(const char *key, const char *value) : name(key), existed(std::getenv(key) != nullptr)
        {
            if (existed) {
                previous = std::getenv(key);
            }
            SetEnvironment(key, value);
        }
        ~ScopedEnvironment()
        {
            SetEnvironment(name.c_str(), existed ? previous.c_str() : nullptr);
        }
    };

    class SandboxProjectTest : public testing::Test {
    protected:
        void SetUp() override
        {
            previousCwd = fs::current_path();
            root = fs::temp_directory_path() / ("sky-sandbox-project-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            ASSERT_TRUE(fs::create_directory(root));
            // An uninitialized Platform keeps the recent-project registry inside this isolated cwd.
            fs::current_path(root);
            sky::ProjectRegistry::Get()->Load();
            module = std::make_unique<SandboxModule>();
            view.SetBounds(sky::ui::UIRect{0, 0, 1200, 800});
            SandboxProjectTestAccess::Bind(*module, view);
        }
        void TearDown() override
        {
            module.reset();
            fs::current_path(previousCwd);
            if (!keepOutput && root.parent_path() == fs::temp_directory_path() && root.filename().string().find("sky-sandbox-project-") == 0) {
                fs::remove_all(root);
            }
        }
        sky::ProcessDesc Python(const std::string &code)
        {
            sky::ProcessDesc desc;
            desc.args = {SKY_TEST_PYTHON, "-u", "-X", "utf8", "-c", code};
            return desc;
        }
        bool Finish()
        {
            const auto deadline = std::chrono::steady_clock::now() + 8s;
            while (SandboxProjectTestAccess::Pending(*module) && std::chrono::steady_clock::now() < deadline) {
                SandboxProjectTestAccess::Poll(*module);
                std::this_thread::sleep_for(5ms);
            }
            return !SandboxProjectTestAccess::Pending(*module);
        }
        fs::path                       root;
        fs::path                       previousCwd;
        ProjectManagerView             view;
        std::unique_ptr<SandboxModule> module;
        bool                           keepOutput = false;
        ScopedEnvironment              engineRoot{"SKY_ENGINE_ROOT", SKY_TEST_ENGINE_ROOT};
        ScopedEnvironment              python{"SKY_PYTHON", SKY_TEST_PYTHON};
    };

    class HostSceneDocument final : public SceneDocument {
    public:
        explicit HostSceneDocument(const SceneDocumentOpenContext &context) : SceneDocument(context.path), world(sky::World::CreateWorld())
        {
        }
        bool Save() override
        {
            if (!saveSucceeds)
                return false;
            ClearDirty();
            return true;
        }
        bool IsReadOnly() const override
        {
            return false;
        }
        sky::World *GetWorld() const override
        {
            return world.Get();
        }
        sky::WorldPtr CreatePlayWorld() override
        {
            return {};
        }
        const std::string &GetLastError() const override
        {
            return error;
        }
        bool saveSucceeds = true;

    private:
        sky::WorldPtr world;
        std::string   error = "injected source save failure";
    };

    TEST_F(SandboxProjectTest, SourceSceneRoutesByExtensionAndKeepsDocumentOnSaveFailure)
    {
        const auto assetRoot = root / "assets";
        ASSERT_TRUE(fs::create_directory(assetRoot));
        const auto path = assetRoot / "demo.usda";
        std::ofstream(path) << "source scene probe";
        sky::ProjectDescriptor descriptor;
        descriptor.id            = "scene-host-test";
        descriptor.name          = "SceneHostTest";
        descriptor.engineVersion = sky::kEngineVersion;
        const auto projectPath   = root / "SceneHostTest.skyproj";
        ASSERT_TRUE(descriptor.Write(projectPath.string()));
        ASSERT_TRUE(SandboxProjectTestAccess::SetProject(*module, projectPath.string()));
        sky::AssetDataBase::Get()->Reset();
        sky::AssetDataBase::Get()->SetWorkSpaceFs(new sky::NativeFileSystem(sky::FilePath(assetRoot)));
        struct RegistryScope {
            ~RegistryScope()
            {
                SceneDocumentBackendRegistry::Get()->Unregister(".usda", "host-test");
                sky::AssetDataBase::Get()->Reset();
                sky::AssetDataBase::Get()->SetWorkSpaceFs({});
            }
        } cleanup;
        std::vector<SceneDocumentOpenContext> opened;
        std::shared_ptr<HostSceneDocument>    latest;
        ASSERT_TRUE(SceneDocumentBackendRegistry::Get()->Register(
            ".usda", "host-test",
            [&](const auto &context) {
                opened.push_back(context);
                latest = std::make_shared<HostSceneDocument>(context);
                return latest;
            },
            {}, "host-specific-profile"));
        SandboxProjectTestAccess::OpenScene(*module, path.string());
        ASSERT_EQ(opened.size(), 1u);
        ASSERT_EQ(SandboxProjectTestAccess::Document(*module), latest);
        EXPECT_TRUE(opened.front().workspaceId.empty());
        EXPECT_EQ(opened.front().profileId, "host-specific-profile");
        const auto first = latest;
        first->MarkDirty();
        first->saveSucceeds = false;
        SandboxProjectTestAccess::OpenScene(*module, (assetRoot / "replacement.world").string());
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), first);
        SandboxProjectTestAccess::CloseScene(*module);
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), first);
        EXPECT_TRUE(first->IsDirty());
        first->saveSucceeds = true;
        SandboxProjectTestAccess::CloseScene(*module);
        EXPECT_FALSE(SandboxProjectTestAccess::Document(*module));
        SandboxProjectTestAccess::OpenAsset(*module, opened.front().sourceId);
        ASSERT_EQ(opened.size(), 2u);
        EXPECT_EQ(opened[0].sourceId, opened[1].sourceId);
        EXPECT_EQ(opened[0].workspaceId, opened[1].workspaceId);
        EXPECT_EQ(opened[0].profileId, opened[1].profileId);
        EXPECT_NE(latest, first);
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), latest);
        SandboxProjectTestAccess::CloseScene(*module);
    }

    class PreparedHostScene final : public PreparedSceneDocument {
    public:
        explicit PreparedHostScene(std::function<bool(const SceneDocumentOpenContext &, std::shared_ptr<SceneDocument> &, std::string &)> commit,
                                   std::string profile = {})
            : PreparedSceneDocument({}, "host-owned initial source bytes", std::move(profile)), commit(std::move(commit))
        {
        }
        bool Commit(const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &error) override
        {
            return commit(context, out, error);
        }

    private:
        std::function<bool(const SceneDocumentOpenContext &, std::shared_ptr<SceneDocument> &, std::string &)> commit;
    };

    class SceneHostMigrationTest : public SandboxProjectTest {
    protected:
        void SetUp() override
        {
            SandboxProjectTest::SetUp();
            assets = root / "assets";
            ASSERT_TRUE(fs::create_directory(assets));
            sky::ProjectDescriptor descriptor;
            descriptor.id            = "scene-migration-host-test";
            descriptor.name          = "SceneMigrationHostTest";
            descriptor.engineVersion = sky::kEngineVersion;
            const auto projectPath   = root / "SceneMigrationHostTest.skyproj";
            ASSERT_TRUE(descriptor.Write(projectPath.string()));
            ASSERT_TRUE(SandboxProjectTestAccess::SetProject(*module, projectPath.string()));
            sky::AssetDataBase::Get()->Reset();
            sky::AssetDataBase::Get()->SetWorkSpaceFs(new sky::NativeFileSystem(sky::FilePath(assets)));
        }
        void TearDown() override
        {
            module.reset();
            SceneDocumentBackendRegistry::Get()->Unregister(".usda", "host-test");
            sky::AssetDataBase::Get()->Reset();
            sky::AssetDataBase::Get()->SetWorkSpaceFs({});
            SandboxProjectTest::TearDown();
        }
        static std::string Read(const fs::path &path)
        {
            std::ifstream stream(path, std::ios::binary);
            return {std::istreambuf_iterator<char>(stream), {}};
        }
        fs::path assets;
    };

    TEST_F(SceneHostMigrationTest, PreflightFailureDoesNotCreateDestinationOrTouchLegacy)
    {
        const auto        legacy = assets / "old.world";
        const auto        target = assets / "converted.usda";
        const std::string bytes  = "unsupported legacy source";
        std::ofstream(legacy) << bytes;
        ASSERT_TRUE(SceneDocumentBackendRegistry::Get()->Register(
            ".usda", "host-test", [](const auto &context) { return std::make_shared<HostSceneDocument>(context); },
            [&](const SceneDocumentCreateRequest &request, std::vector<std::string> &report, std::string &error) {
                EXPECT_TRUE(request.legacy.has_value());
                EXPECT_EQ(request.legacy->sourceBytes, bytes);
                EXPECT_FALSE(fs::exists(target));
                report.push_back("actors[0].components[1]: unsupported component");
                error = report.front();
                return std::shared_ptr<PreparedSceneDocument>{};
            }));
        SandboxProjectTestAccess::CreateScene(*module, target.string(), legacy.string());
        EXPECT_FALSE(fs::exists(target));
        EXPECT_FALSE(sky::AssetDataBase::Get()->FindAsset("workspace", sky::FilePath("converted.usda")));
        EXPECT_EQ(Read(legacy), bytes);
        EXPECT_NE(SandboxProjectTestAccess::Error(*module).find("unsupported component"), std::string::npos);
    }

    TEST_F(SceneHostMigrationTest, PreparedImportReceivesRegisteredIdentityAndActivatesCompleteCandidate)
    {
        const auto        legacy = assets / "old.world";
        const auto        target = assets / "converted.usda";
        const std::string bytes  = "captured legacy fixture";
        std::ofstream(legacy) << bytes;
        std::shared_ptr<HostSceneDocument> candidate;
        bool                               prepared = false;
        ASSERT_TRUE(SceneDocumentBackendRegistry::Get()->Register(
            ".usda", "host-test", [](const auto &context) { return std::make_shared<HostSceneDocument>(context); },
            [&](const SceneDocumentCreateRequest &request, std::vector<std::string> &, std::string &) {
                prepared = true;
                EXPECT_FALSE(fs::exists(target));
                EXPECT_EQ(request.legacy->sourceBytes, bytes);
                return std::make_shared<PreparedHostScene>(
                    [&](const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &) {
                        EXPECT_TRUE(prepared);
                        EXPECT_TRUE(fs::exists(target));
                        const auto source = sky::AssetDataBase::Get()->FindAsset(context.sourceId);
                        EXPECT_TRUE(source);
                        EXPECT_EQ(context.path, fs::weakly_canonical(target).string());
                        EXPECT_EQ(context.profileId, "host-create-profile");
                        EXPECT_EQ(Read(target), "host-owned initial source bytes");
                        EXPECT_FALSE(SandboxProjectTestAccess::Document(*module));
                        candidate = std::make_shared<HostSceneDocument>(context);
                        out       = candidate;
                        return true;
                    },
                    "host-create-profile");
            },
            "host-create-profile"));
        SandboxProjectTestAccess::CreateScene(*module, target.string(), legacy.string());
        ASSERT_TRUE(candidate);
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), candidate);
        EXPECT_EQ(Read(legacy), bytes);
        EXPECT_EQ(Read(target), "host-owned initial source bytes");
        // Existing destinations are never handed to the provider for overwrite.
        prepared = false;
        SandboxProjectTestAccess::CreateScene(*module, target.string(), legacy.string());
        EXPECT_FALSE(prepared);
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), candidate);
    }

    TEST_F(SceneHostMigrationTest, CommitFailureKeepsActiveDocumentAndReportsRegisteredDestination)
    {
        const auto old    = assets / "active.usda";
        const auto target = assets / "new.usda";
        std::ofstream(old) << "source scene probe";
        ASSERT_TRUE(SceneDocumentBackendRegistry::Get()->Register(
            ".usda", "host-test",
            [&](const auto &context) { return std::make_shared<HostSceneDocument>(context); },
            [](const SceneDocumentCreateRequest &request, std::vector<std::string> &, std::string &) {
                EXPECT_FALSE(request.legacy);
                return std::make_shared<PreparedHostScene>([](const auto &, auto &, std::string &error) {
                    error = "injected preview build failure";
                    return false;
                });
            }));
        SandboxProjectTestAccess::OpenScene(*module, old.string());
        const auto active = SandboxProjectTestAccess::Document(*module);
        ASSERT_TRUE(active);
        SandboxProjectTestAccess::CreateScene(*module, target.string());
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), active);
        EXPECT_TRUE(fs::exists(target));
        EXPECT_TRUE(sky::AssetDataBase::Get()->FindAsset("workspace", sky::FilePath("new.usda")));
        EXPECT_NE(SandboxProjectTestAccess::Error(*module).find("injected preview build failure"), std::string::npos);
    }

    TEST_F(SceneHostMigrationTest, SceneRequestsWaitForDrainAndDiscardStaleDocumentActions)
    {
        const auto first  = assets / "first.usda";
        const auto second = assets / "second.usda";
        std::ofstream(first) << "probe";
        std::ofstream(second) << "probe";
        unsigned opens = 0;
        ASSERT_TRUE(SceneDocumentBackendRegistry::Get()->Register(".usda", "host-test", [&](const auto &context) {
            ++opens;
            return std::make_shared<HostSceneDocument>(context);
        }));
        SandboxProjectTestAccess::QueueOpen(*module, first.string());
        EXPECT_EQ(opens, 0u);
        EXPECT_FALSE(SandboxProjectTestAccess::Document(*module));
        SandboxProjectTestAccess::Drain(*module);
        EXPECT_EQ(opens, 1u);
        const auto old = SandboxProjectTestAccess::Document(*module);
        SandboxProjectTestAccess::QueueSave(*module);
        SandboxProjectTestAccess::OpenScene(*module, second.string());
        const auto next = SandboxProjectTestAccess::Document(*module);
        ASSERT_NE(old, next);
        next->MarkDirty();
        SandboxProjectTestAccess::Drain(*module);
        EXPECT_TRUE(next->IsDirty());
    }

    TEST_F(SceneHostMigrationTest, LegacyOpensReadOnlyAndMissingUsdProviderNeverCreatesLegacyFallback)
    {
        const auto legacy = assets / "old.world";
        {
            WorldDocument document(legacy.string(), WorldDocument::Access::LEGACY_EDITABLE);
            ASSERT_TRUE(document.Save());
        }
        const auto bytes = Read(legacy);
        SandboxProjectTestAccess::OpenScene(*module, legacy.string());
        const auto document = SandboxProjectTestAccess::Document(*module);
        ASSERT_TRUE(document);
        EXPECT_TRUE(document->IsReadOnly());
        EXPECT_FALSE(document->AllowsStructuralEditing());
        EXPECT_FALSE(document->AllowsDirectWorldEditing());
        EXPECT_FALSE(document->AllowsWorldConfiguration());
        EXPECT_FALSE(document->Save());
        EXPECT_EQ(Read(legacy), bytes);
        const auto target = assets / "new.usda";
        SandboxProjectTestAccess::CreateScene(*module, target.string());
        EXPECT_FALSE(fs::exists(target));
        std::ofstream(target) << "source scene probe";
        const auto source = sky::AssetDataBase::Get()->RegisterAsset("workspace", sky::FilePath("new.usda"), false);
        ASSERT_TRUE(source);
        SandboxProjectTestAccess::OpenAsset(*module, source->uuid);
        EXPECT_EQ(SandboxProjectTestAccess::Document(*module), document);
        EXPECT_NE(SandboxProjectTestAccess::Error(*module).find("USD scene authoring is unavailable"), std::string::npos);
    }

#if defined(_WIN32)
    TEST_F(SandboxProjectTest, ScanFailureKeepsHubAndReleasesProjectLockForRetry)
    {
        ASSERT_TRUE(sky::Platform::Get()->Init({}));
        struct PlatformScope {
            ~PlatformScope()
            {
                sky::Platform::Get()->Shutdown();
            }
        } platformScope;
        const auto             path = root / "ScanFailure.skyproj";
        sky::ProjectDescriptor descriptor;
        descriptor.id            = "scan-failure";
        descriptor.name          = "ScanFailure";
        descriptor.engineVersion = sky::kEngineVersion;
        ASSERT_TRUE(descriptor.Write(path.string()));
        std::ofstream(root / "assets") << "not a directory";
        for (int attempt = 0; attempt < 2; ++attempt) {
            SandboxProjectTestAccess::Open(*module, path.string());
            EXPECT_TRUE(SandboxProjectTestAccess::HasHub(*module, view));
            EXPECT_FALSE(SandboxProjectTestAccess::Locked(*module));
            EXPECT_NE(view.GetStatus().find("Failed to scan assets at "), std::string::npos);
            EXPECT_NE(view.GetStatus().find((root / "assets").string()), std::string::npos);
            std::error_code error;
            EXPECT_FALSE(fs::exists(root / "cache" / "editor.lock", error));
            EXPECT_FALSE(error);
            EXPECT_TRUE(sky::AssetDataBase::Get()->GetSources().empty());
            EXPECT_TRUE(sky::AssetDataBase::Get()->GetMounts().empty());
            EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
        }
    }
#endif

    TEST_F(SandboxProjectTest, SlowChildReportsProgressWithoutBlockingAndGuardsHubActions)
    {
        const auto started = std::chrono::steady_clock::now();
        SandboxProjectTestAccess::Start(*module,
                                        Python("import sys,time; sys.stdout.write('[sky-cre'); sys.stdout.flush(); time.sleep(.05); "
                                               "print('ate] templates',flush=True); time.sleep(3)"),
                                        "missing.skyproj");
        EXPECT_LT(std::chrono::steady_clock::now() - started, 500ms);
        ASSERT_TRUE(view.IsBusy());
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (view.GetStatus().find("copying game template") == std::string::npos && std::chrono::steady_clock::now() < deadline) {
            SandboxProjectTestAccess::Poll(*module);
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_NE(view.GetStatus().find("copying game template"), std::string::npos);
        while (view.GetStatus().find("(1s)") == std::string::npos && std::chrono::steady_clock::now() < deadline) {
            SandboxProjectTestAccess::Poll(*module);
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_NE(view.GetStatus().find("(1s)"), std::string::npos);
        EXPECT_TRUE(SandboxProjectTestAccess::Pending(*module));
        const auto status = view.GetStatus();
        SandboxProjectTestAccess::Create(*module, (root / "Duplicate").string());
        EXPECT_EQ(view.GetStatus(), status);
        EXPECT_FALSE(fs::exists(root / "Duplicate"));
        int newCalls  = 0;
        int quitCalls = 0;
        view.onNew    = [&] { ++newCalls; };
        view.onQuit   = [&] { ++quitCalls; };
        for (int button : {1, 2}) {
            const auto              rect = view.TopButtonRect(button);
            sky::ui::UIPointerEvent event;
            event.action = sky::ui::UIPointerAction::DOWN;
            event.x      = (rect.left + rect.right) * 0.5f;
            event.y      = (rect.top + rect.bottom) * 0.5f;
            view.OnPointerEvent(event);
        }
        EXPECT_EQ(newCalls, 0);
        EXPECT_EQ(quitCalls, 1);
        const auto shutdownStarted = std::chrono::steady_clock::now();
        module->Shutdown();
        EXPECT_LT(std::chrono::steady_clock::now() - shutdownStarted, 2s);
        EXPECT_FALSE(SandboxProjectTestAccess::Pending(*module));
        EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
    }

    TEST_F(SandboxProjectTest, TimeoutRestoresActionsWithoutRegisteringProject)
    {
        SandboxProjectTestAccess::Start(*module, Python("import time; time.sleep(10)"), "missing.skyproj", 100ms);
        ASSERT_TRUE(Finish());
        EXPECT_FALSE(view.IsBusy());
        EXPECT_NE(view.GetStatus().find("timed out"), std::string::npos);
        EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
    }

    TEST_F(SandboxProjectTest, MissingPythonRestoresActions)
    {
        sky::ProcessDesc desc;
        desc.args = {(root / "missing-python-executable").string()};
        SandboxProjectTestAccess::Start(*module, std::move(desc), "missing.skyproj");
        ASSERT_TRUE(Finish());
        EXPECT_FALSE(view.IsBusy());
        EXPECT_NE(view.GetStatus().find("Cannot start Python"), std::string::npos);
        EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
    }

    TEST_F(SandboxProjectTest, DrainsBothPipesAndReportsNonzeroExit)
    {
        SandboxProjectTestAccess::Start(*module,
                                        Python("import sys; sys.stdout.write('o'*65536); sys.stdout.flush(); "
                                               "sys.stderr.write('e'*65536); sys.stderr.write('failure-sentinel'); sys.exit(7)"),
                                        "missing.skyproj");
        ASSERT_TRUE(Finish());
        EXPECT_FALSE(view.IsBusy());
        EXPECT_NE(view.GetStatus().find("exit 7"), std::string::npos);
        EXPECT_NE(view.GetStatus().find("failure-sentinel"), std::string::npos);
        EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
    }

    TEST_F(SandboxProjectTest, ZeroExitRequiresValidDescriptor)
    {
        for (const char *contents : {"", "broken-json", "{}"}) {
            const auto path = root / "Invalid.skyproj";
            if (*contents) {
                std::ofstream(path) << contents;
            }
            SandboxProjectTestAccess::Start(*module, Python("pass"), path.string());
            ASSERT_TRUE(Finish());
            EXPECT_FALSE(view.IsBusy());
            EXPECT_NE(view.GetStatus().find("missing or invalid"), std::string::npos);
            EXPECT_TRUE(sky::ProjectRegistry::Get()->Recent().empty());
        }
    }

    TEST_F(SandboxProjectTest, RealCreationInNonAsciiDirectory)
    {
        const auto target = root / std::filesystem::path(u8"\u4e34\u65f6\u5de5\u7a0b") / "UnicodePath";
        const auto path   = target / "UnicodePath.skyproj";
        SandboxProjectTestAccess::Create(*module, target.string());
        ASSERT_TRUE(Finish());
        EXPECT_FALSE(view.IsBusy());
        EXPECT_EQ(view.GetStatus(), "Created UnicodePath - select it and click Open");
        EXPECT_TRUE(fs::is_regular_file(path));
        ASSERT_EQ(sky::ProjectRegistry::Get()->Recent().size(), 1u);
        EXPECT_EQ(sky::ProjectRegistry::Get()->Recent().front(), path.string());
    }

    TEST_F(SandboxProjectTest, RealCreationWithSpacesAndShellCharacters)
    {
        const std::string name   = "Sandbox Verify & Space";
        const auto        target = root / name;
        const auto        path   = target / (name + ".skyproj");
        SandboxProjectTestAccess::Create(*module, target.string());
        ASSERT_TRUE(view.IsBusy());
        ASSERT_TRUE(Finish()) << view.GetStatus();
        EXPECT_FALSE(view.IsBusy());
        ASSERT_EQ(view.GetStatus(), "Created " + name + " - select it and click Open");
        sky::ProjectDescriptor descriptor;
        ASSERT_TRUE(descriptor.Read(path.string()));
        EXPECT_EQ(descriptor.name, name);
        ASSERT_EQ(descriptor.modules.size(), 1u);
        for (const char *dir : {"assets", "configs", "cache", "native/android", "native/ios", "native/macos", "native/windows"}) {
            EXPECT_TRUE(fs::is_directory(target / dir)) << dir;
        }
        for (const char *file : {"native/CMakeLists.txt", "native/CMakePresets.json", "native/source/CMakeLists.txt", "native/windows/main.cpp",
                                 "configs/modules_game.json", "export_presets.json"}) {
            EXPECT_TRUE(fs::is_regular_file(target / file)) << file;
        }
        EXPECT_TRUE(fs::is_regular_file(target / "native/source/src" / (descriptor.modules.front() + ".cpp")));
        sky::ProjectRegistry::Get()->Load();
        ASSERT_EQ(sky::ProjectRegistry::Get()->Recent().size(), 1u);
        EXPECT_EQ(sky::ProjectRegistry::Get()->Recent().front(), path.string());
        SandboxProjectTestAccess::Create(*module, target.string());
        EXPECT_FALSE(SandboxProjectTestAccess::Pending(*module));
        EXPECT_NE(view.GetStatus().find("Target already exists"), std::string::npos);
        keepOutput = std::getenv("SKY_KEEP_PROJECT_TEST_OUTPUT") != nullptr;
        if (keepOutput) {
            std::cout << "Verified project: " << path.string() << std::endl;
        }
    }
} // namespace

TEST(SandboxCreationActions, RegistryChangesDriveMenuAndRetainUndoCreationData)
{
    using namespace sky::editor;
    EditorCore::Init();
    {
        SandboxModule module;
        SandboxProjectTestAccess::PrepareCreation(module);
        auto                       creationData = std::make_shared<std::string>("From plugin");
        std::weak_ptr<std::string> alive        = creationData;
        ASSERT_TRUE(EditorActorCreation::Get()->RegisterCreation({"test.menu", "Plugin Actor", "Test", 42, [creationData](sky::Actor &actor) {
                                                                      actor.SetName(*creationData);
                                                                      return true;
                                                                  }}));
        creationData.reset();
        SandboxProjectTestAccess::RefreshCreation(module);
        auto *actions = EditorActionRegistry::Get();
        ASSERT_NE(actions->Find("scene.create.test.menu"), nullptr);
        ASSERT_TRUE(actions->Invoke("scene.create.test.menu"));
        EXPECT_EQ(SandboxProjectTestAccess::ActorCount(module), 1u);
        ASSERT_TRUE(EditorActorCreation::Get()->UnRegisterCreation("test.menu"));
        actions->Invoke("scene.create.test.menu");
        EXPECT_EQ(SandboxProjectTestAccess::ActorCount(module), 1u);
        SandboxProjectTestAccess::RefreshCreation(module);
        EXPECT_EQ(actions->Find("scene.create.test.menu"), nullptr);
        EXPECT_FALSE(alive.expired());
        ASSERT_TRUE(EditorCore::GetCommandService().Undo());
        EXPECT_EQ(SandboxProjectTestAccess::ActorCount(module), 0u);
        ASSERT_TRUE(EditorCore::GetCommandService().Redo());
        EXPECT_EQ(SandboxProjectTestAccess::ActorCount(module), 1u);
        EditorCore::GetCommandService().Clear();
        EXPECT_TRUE(alive.expired());
    }
    EditorCore::Shutdown();
}

TEST(SandboxCreationActions, SourceDescriptorsAndHistoryWaitForSafeDrainAndRejectStaleContext)
{
    using namespace sky::editor;
    EditorCore::Init();
    {
        SandboxModule module;
        auto          document = std::make_shared<sky::editor::test::StructureDocument>();
        SandboxProjectTestAccess::PrepareSource(module, document);
        SandboxProjectTestAccess::RefreshCreation(module);
        auto *actions = EditorActionRegistry::Get();
        ASSERT_NE(actions->Find("scene.create.source-empty"), nullptr);
        ASSERT_TRUE(actions->Invoke("scene.create.source-empty"));
        EXPECT_EQ(document->made, 0);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 0u);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->made, 1);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 1u);
        EXPECT_FALSE(document->retired);
        auto &commands = EditorCore::GetCommandService();
        ASSERT_TRUE(commands.RequestUndo());
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 1u);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 0u);
        ASSERT_TRUE(commands.RequestRedo());
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 0u);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 1u);
        ASSERT_TRUE(actions->Invoke("scene.create.source-empty"));
        SandboxProjectTestAccess::Drain(module);
        ASSERT_EQ(document->GetWorld()->GetActors().size(), 2u);
        ASSERT_TRUE(commands.RequestUndo());
        ASSERT_TRUE(commands.RequestUndo());
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 2u);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 0u);
        ASSERT_TRUE(commands.RequestRedo());
        ASSERT_TRUE(commands.RequestRedo());
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 2u);
        ASSERT_TRUE(commands.RequestUndo());
        ASSERT_TRUE(commands.RequestRedo());
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 2u);
        EXPECT_EQ(commands.GetUndoCount(), 2u);
        ASSERT_TRUE(commands.RequestUndo());
        commands.Clear();
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 2u);
        EXPECT_NE(SandboxProjectTestAccess::Error(module).find("history changed"), std::string::npos);
        ASSERT_TRUE(actions->Invoke("scene.create.source-empty"));
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(commands.GetUndoCount(), 1u);
        const auto sourceRevision = document->GetEditRevision();
        ASSERT_TRUE(SandboxProjectTestAccess::QueueClearHistory(module));
        EXPECT_EQ(commands.GetUndoCount(), 1u);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(commands.GetUndoCount(), 0u);
        EXPECT_EQ(document->GetEditRevision(), sourceRevision);
        actions->Remove("global", "scene.create.source-empty");
    }
    EditorCore::Shutdown();
}

TEST(SandboxPropertyRequests, ReleasedGestureCommitsBeforeImmediatelyQueuedSaveAndPlay)
{
    using namespace sky;
    using namespace sky::editor;
    class CapturedDocument final : public WorldDocument {
    public:
        class QueuedTransform final : public UndoCommand {
        public:
            explicit QueuedTransform(UndoCommandPtr command) : command(std::move(command))
            {
            }
            void Do() override
            {
                TryDo();
            }
            void Undo() override
            {
                TryUndo();
            }
            bool TryDo() override
            {
                return command && command->TryDo();
            }
            bool TryUndo() override
            {
                return command && command->TryUndo();
            }
            CommandExecutionMode GetExecutionMode() const override
            {
                return CommandExecutionMode::HOST_SAFE_TICK;
            }
            std::function<void()> TakeCommittedNotification() override
            {
                return command->TakeCommittedNotification();
            }
            UndoCommandPtr command;
        };
        CapturedDocument() : WorldDocument("", Access::LEGACY_EDITABLE)
        {
            actor = GetWorld()->CreateActor("Captured")->GetUuid();
        }
        bool Save() override
        {
            saved = GetWorld()->GetActorByUuid(actor)->GetComponent<TransformComponent>()->GetLocalTranslation();
            ++saves;
            ClearDirty();
            return true;
        }
        WorldPtr CreatePlayWorld() override
        {
            played = GetWorld()->GetActorByUuid(actor)->GetComponent<TransformComponent>()->GetLocalTranslation();
            ++plays;
            return WorldDocument::CreatePlayWorld();
        }
        UndoCommandPtr MakeTransformCommand(const SceneTransformState &expected, const Transform &after) override
        {
            return std::make_unique<QueuedTransform>(WorldDocument::MakeTransformCommand(expected, after));
        }
        void ReleasePlayWorld(const World *) override
        {
            ++released;
        }
        Uuid    actor;
        Vector3 saved, played;
        int     saves = 0, plays = 0, released = 0;
    };
    SandboxModule module;
    auto          document = std::make_shared<CapturedDocument>();
    SandboxProjectTestAccess::PrepareSource(module, document);
    SandboxProjectTestAccess::Select(module, document->actor);
    auto &viewport = SandboxProjectTestAccess::Viewport(module);
    auto &commands = EditorCore::GetCommandService();
    ASSERT_TRUE(viewport.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    viewport.MovePointer({500, 300});
    viewport.Release();
    SandboxProjectTestAccess::QueueSave(module);
    SandboxProjectTestAccess::QueuePlay(module);
    EXPECT_EQ(document->saves, 0);
    EXPECT_EQ(document->plays, 0);
    EXPECT_EQ(commands.GetUndoCount(), 0U);
    SandboxProjectTestAccess::Drain(module);
    EXPECT_EQ(commands.GetUndoCount(), 1U);
    EXPECT_EQ(document->saves, 1);
    EXPECT_EQ(document->plays, 1);
    EXPECT_GT(document->saved.x, 0.0F);
    EXPECT_EQ(document->played, document->saved);
    EXPECT_FALSE(viewport.HasGesture());
    SandboxProjectTestAccess::StopPlay(module);
    EXPECT_EQ(document->released, 1);
    ASSERT_TRUE(commands.Undo());
    ASSERT_TRUE(viewport.BeginDrag(GizmoHandle::X, {430, 300}, {800, 600}, {}));
    viewport.MovePointer({500, 300});
    SandboxProjectTestAccess::QueuePlay(module);
    SandboxProjectTestAccess::Drain(module);
    EXPECT_EQ(document->plays, 1);
    EXPECT_NE(SandboxProjectTestAccess::Error(module).find("Finish or cancel"), std::string::npos);
    viewport.Cancel();
}

TEST(SandboxPropertyRequests, DeferredExecutionRebindsBeforeCompletionAndCancelsStaleOrClosingRequests)
{
    using namespace sky::editor;
    EditorCore::Init();
    auto                           document = std::make_shared<sky::editor::test::StructureDocument>();
    auto                          &commands = EditorCore::GetCommandService();
    std::vector<CommandCompletion> results;
    const auto                     make = [&]() {
        SceneStructureRequest request;
        request.expected.revision = document->GetEditRevision();
        request.creatorId         = "source-empty";
        request.createdEntity     = sky::Uuid::Create();
        return document->MakeStructureCommand(request);
    };
    {
        SandboxModule module;
        SandboxProjectTestAccess::PrepareSource(module, document);
        const auto done = [&](CommandCompletion result) {
            results.push_back(result);
            if (result == CommandCompletion::SUCCEEDED)
                EXPECT_FALSE(document->retired);
        };
        ASSERT_EQ(commands.RequestExecute(make(), done), CommandSubmission::QUEUED);
        EXPECT_TRUE(document->GetWorld()->GetActors().empty());
        EXPECT_TRUE(results.empty());
        ASSERT_TRUE(commands.RequestUndo());
        SandboxProjectTestAccess::Drain(module);
        EXPECT_TRUE(document->GetWorld()->GetActors().empty());
        EXPECT_EQ(results, (std::vector<CommandCompletion>{CommandCompletion::SUCCEEDED}));
        ASSERT_TRUE(commands.RequestRedo());
        SandboxProjectTestAccess::Drain(module);
        ASSERT_EQ(document->GetWorld()->GetActors().size(), 1u);
        ASSERT_EQ(commands.RequestExecute(make(), done), CommandSubmission::QUEUED);
        commands.Clear();
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->GetWorld()->GetActors().size(), 1u);
        EXPECT_EQ(results.back(), CommandCompletion::CANCELLED);
        ASSERT_EQ(commands.RequestExecute(make(), done), CommandSubmission::QUEUED);
        SandboxProjectTestAccess::CancelRequests(module);
        EXPECT_EQ(results.back(), CommandCompletion::CANCELLED);
        EXPECT_EQ(results.size(), 3u);
        ASSERT_EQ(commands.RequestExecute(make(), done), CommandSubmission::QUEUED);
    }
    EXPECT_EQ(results.back(), CommandCompletion::CANCELLED);
    EXPECT_EQ(results.size(), 4u);
    EditorCore::Shutdown();
}

TEST(SandboxPropertyRequests, ClearOpinionActionsUseStableFieldIdentityAndDeferredCommandsEvenAtDefaultValue)
{
    using namespace sky;
    using namespace sky::editor;
    class OpinionDocument final : public WorldDocument, public IEditorPropertySource {
    public:
        OpinionDocument() : WorldDocument("", Access::LEGACY_EDITABLE)
        {
            entity = GetWorld()->CreateActor()->GetUuid();
        }
        IEditorPropertySource *GetPropertySource() override
        {
            return this;
        }
        bool SupportsStructureCommands() const override
        {
            return true;
        }
        uint64_t GetEditRevision() const override
        {
            return revision;
        }
        std::vector<PropertyObject> Resolve(const Uuid &id) const override
        {
            return id == entity ? std::vector<PropertyObject>{{&properties, GetTypeNode(TypeInfo<sky::editor::test::TestObject>::RegisteredId())}}
                                : std::vector<PropertyObject>{};
        }
        bool CanClearOpinion(const Uuid &id, const PropertyDescriptor &property) const override
        {
            return id == entity && authored && property.IsBoundTo(&properties) && property.GetName() == "value";
        }
        UndoCommandPtr MakeClearOpinionCommand(const Uuid &id, const PropertyDescriptor &property) override
        {
            if (!CanClearOpinion(id, property))
                return {};
            class Clear final : public UndoCommand {
            public:
                explicit Clear(OpinionDocument &owner) : owner(owner), lifetime(owner.GetEditLifetime())
                {
                }
                CommandExecutionMode GetExecutionMode() const override
                {
                    return CommandExecutionMode::HOST_SAFE_TICK;
                }
                void Do() override
                {
                    TryDo();
                }
                void Undo() override
                {
                    TryUndo();
                }
                bool TryDo() override
                {
                    if (lifetime.expired())
                        return false;
                    owner.authored = false;
                    ++owner.revision;
                    owner.MarkDirty();
                    return true;
                }
                bool TryUndo() override
                {
                    if (lifetime.expired())
                        return false;
                    owner.authored = true;
                    ++owner.revision;
                    return true;
                }
                OpinionDocument    &owner;
                std::weak_ptr<void> lifetime;
            };
            return std::make_unique<Clear>(*this);
        }
        mutable sky::editor::test::TestObject properties;
        Uuid                                  entity;
        bool                                  authored = true;
        uint64_t                              revision = 0;
    };
    auto          document = std::make_shared<OpinionDocument>();
    SandboxModule module;
    SandboxProjectTestAccess::PrepareSource(module, document);
    SandboxProjectTestAccess::Select(module, document->entity);
    SandboxProjectTestAccess::RefreshOpinions(module);
    const auto id      = "scene.opinion.clear." + TypeInfo<sky::editor::test::TestObject>::RegisteredId().ToString() + ".value";
    auto      *actions = EditorActionRegistry::Get();
    ASSERT_NE(actions->Find(id), nullptr);
    EXPECT_FLOAT_EQ(document->properties.value, 0);
    ASSERT_TRUE(actions->Invoke(id));
    EXPECT_TRUE(document->authored);
    EXPECT_FALSE(document->IsDirty());
    EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 0u);
    SandboxProjectTestAccess::Drain(module);
    EXPECT_FALSE(document->authored);
    EXPECT_TRUE(document->IsDirty());
    EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 1u);
    SandboxProjectTestAccess::RefreshOpinions(module);
    EXPECT_EQ(actions->Find(id), nullptr);
    ASSERT_TRUE(EditorCore::GetCommandService().RequestUndo());
    SandboxProjectTestAccess::Drain(module);
    EXPECT_TRUE(document->authored);
}

TEST(SandboxPropertyRequests, FailedExecutionCompletesOnceWithoutHistoryOrSourceMutation)
{
    using namespace sky::editor;
    class FailedCommand final : public UndoCommand {
    public:
        CommandExecutionMode GetExecutionMode() const override
        {
            return CommandExecutionMode::HOST_SAFE_TICK;
        }
        void Do() override
        {
        }
        void Undo() override
        {
        }
        bool TryDo() override
        {
            return false;
        }
    };
    auto          document = std::make_shared<sky::editor::test::StructureDocument>();
    SandboxModule module;
    SandboxProjectTestAccess::PrepareSource(module, document);
    std::vector<CommandCompletion> results;
    auto                          &commands = EditorCore::GetCommandService();
    ASSERT_EQ(commands.RequestExecute(std::make_unique<FailedCommand>(), [&](CommandCompletion result) { results.push_back(result); }),
              CommandSubmission::QUEUED);
    SandboxProjectTestAccess::Drain(module);
    EXPECT_EQ(results, (std::vector<CommandCompletion>{CommandCompletion::FAILED}));
    EXPECT_EQ(commands.GetUndoCount(), 0u);
    EXPECT_FALSE(document->IsDirty());
    EXPECT_EQ(document->GetEditRevision(), 0u);
    SandboxProjectTestAccess::CancelRequests(module);
    EXPECT_EQ(results.size(), 1u);
}

TEST(SandboxPropertyRequests, SourceComponentCommandsShareTheSaveAndPlayQueue)
{
    using namespace sky;
    using namespace sky::editor;
    class ComponentDocument final : public WorldDocument {
    public:
        ComponentDocument() : WorldDocument("", Access::LEGACY_EDITABLE)
        {
            entity = GetWorld()->CreateActor("Source component")->GetUuid();
        }
        bool AllowsDirectWorldEditing() const override
        {
            return false;
        }
        uint64_t GetEditRevision() const override
        {
            return revision;
        }
        bool CanComponent(const SceneComponentRequest &request) const override
        {
            auto *actor = GetWorld()->GetActorByUuid(entity);
            return actor && request.entity == entity && request.incarnation == actor->GetIncarnation() && request.revision == revision &&
                   request.componentType == TypeInfo<SimpleRotateComponent>::RegisteredId() &&
                   ((request.operation == SceneComponentOperation::ADD && !actor->GetComponent<SimpleRotateComponent>()) ||
                    (request.operation == SceneComponentOperation::REMOVE && actor->GetComponent<SimpleRotateComponent>()));
        }
        UndoCommandPtr MakeComponentCommand(const SceneComponentRequest &request) override
        {
            if (!CanComponent(request))
                return {};
            class Edit final : public UndoCommand {
            public:
                Edit(ComponentDocument &owner, bool add) : owner(owner), lifetime(owner.GetEditLifetime()), add(add)
                {
                }
                CommandExecutionMode GetExecutionMode() const override
                {
                    return CommandExecutionMode::HOST_SAFE_TICK;
                }
                void Do() override
                {
                    TryDo();
                }
                void Undo() override
                {
                    TryUndo();
                }
                bool TryDo() override
                {
                    return Apply(add);
                }
                bool TryUndo() override
                {
                    return Apply(!add);
                }

            private:
                bool Apply(bool present)
                {
                    if (lifetime.expired())
                        return false;
                    auto *actor = owner.GetWorld()->GetActorByUuid(owner.entity);
                    if (!actor || static_cast<bool>(actor->GetComponent<SimpleRotateComponent>()) == present)
                        return false;
                    if (present) {
                        if (!actor->AddComponent<SimpleRotateComponent>())
                            return false;
                    } else {
                        actor->RemoveComponent<SimpleRotateComponent>();
                    }
                    ++owner.revision;
                    owner.MarkDirty();
                    return true;
                }
                ComponentDocument  &owner;
                std::weak_ptr<void> lifetime;
                bool                add;
            };
            return std::make_unique<Edit>(*this, request.operation == SceneComponentOperation::ADD);
        }
        bool Save() override
        {
            saved.push_back(GetWorld()->GetActorByUuid(entity)->GetComponent<SimpleRotateComponent>() != nullptr);
            ClearDirty();
            return true;
        }
        WorldPtr CreatePlayWorld() override
        {
            played.push_back(GetWorld()->GetActorByUuid(entity)->GetComponent<SimpleRotateComponent>() != nullptr);
            return World::CreateWorld();
        }
        Uuid              entity;
        uint64_t          revision = 0;
        std::vector<bool> saved, played;
    };
    EditorCore::Init();
    {
        SandboxModule module;
        const auto    document = std::make_shared<ComponentDocument>();
        SandboxProjectTestAccess::PrepareSource(module, document);
        SandboxProjectTestAccess::Select(module, document->entity);
        const auto type = TypeInfo<SimpleRotateComponent>::RegisteredId();
        EXPECT_FALSE(SandboxProjectTestAccess::RequestComponent(module, TypeInfo<TransformComponent>::RegisteredId(), true));
        ASSERT_TRUE(SandboxProjectTestAccess::RequestComponent(module, type, true));
        SandboxProjectTestAccess::QueueSave(module);
        SandboxProjectTestAccess::QueuePlay(module);
        EXPECT_EQ(document->GetWorld()->GetActorByUuid(document->entity)->GetComponent<SimpleRotateComponent>(), nullptr);
        EXPECT_TRUE(document->saved.empty());
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->saved, std::vector<bool>{true});
        EXPECT_EQ(document->played, std::vector<bool>{true});
        EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 1U);
        SandboxProjectTestAccess::StopPlay(module);
        ASSERT_TRUE(SandboxProjectTestAccess::RequestComponent(module, type, false));
        SandboxProjectTestAccess::QueueSave(module);
        SandboxProjectTestAccess::QueuePlay(module);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_EQ(document->saved, (std::vector<bool>{true, false}));
        EXPECT_EQ(document->played, (std::vector<bool>{true, false}));
        EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 2U);
        SandboxProjectTestAccess::StopPlay(module);
    }
    EditorCore::Shutdown();
}

TEST(SandboxPropertyRequests, WorldConfigEnableWaitsForTickAndPrecedesImmediateSaveAndPlay)
{
    using namespace sky;
    using namespace sky::editor;
    class ConfigDocument final : public WorldDocument {
    public:
        ConfigDocument() : WorldDocument("", Access::LEGACY_EDITABLE), value(std::in_place_type<sky::editor::test::TestConfig>)
        {
        }
        std::vector<std::string> GetSubSystemNames() const override
        {
            return {"DeferredConfig"};
        }
        Any *EnsureSubSystemConfig(const std::string &name) override
        {
            return name == "DeferredConfig" ? &value : nullptr;
        }
        bool IsSubSystemEnabled(const std::string &name, bool &out) const override
        {
            if (name != "DeferredConfig" || !present)
                return false;
            out = enabled;
            return true;
        }
        uint64_t GetEditRevision() const override
        {
            return revision;
        }
        uint64_t GetConfigRevision() const override
        {
            return revision;
        }
        UndoCommandPtr MakeSubSystemEnabledCommand(const std::string &name, bool after) override
        {
            if (name != "DeferredConfig")
                return {};
            class Toggle final : public UndoCommand {
            public:
                Toggle(ConfigDocument &owner, bool after)
                    : owner(owner), lifetime(owner.GetLifetime()), before(owner.enabled), beforePresent(owner.present), after(after)
                {
                }
                void Do() override
                {
                    TryDo();
                }
                void Undo() override
                {
                    TryUndo();
                }
                CommandExecutionMode GetExecutionMode() const override
                {
                    return CommandExecutionMode::HOST_SAFE_TICK;
                }
                bool TryDo() override
                {
                    return Apply(after, true);
                }
                bool TryUndo() override
                {
                    return Apply(before, beforePresent);
                }

            private:
                bool Apply(bool enabled, bool present)
                {
                    if (lifetime.expired())
                        return false;
                    owner.enabled = enabled;
                    owner.present = present;
                    ++owner.revision;
                    owner.MarkDirty();
                    return true;
                }
                ConfigDocument     &owner;
                std::weak_ptr<void> lifetime;
                bool                before, beforePresent, after;
            };
            return std::make_unique<Toggle>(*this, after);
        }
        bool Save() override
        {
            saved = present && enabled;
            ++saves;
            ClearDirty();
            return true;
        }
        WorldPtr CreatePlayWorld() override
        {
            played = present && enabled;
            ++plays;
            return WorldDocument::CreatePlayWorld();
        }
        Any      value;
        bool     present = false, enabled = false, saved = false, played = false;
        uint64_t revision = 0;
        int      saves = 0, plays = 0;
    };
    EditorCore::Init();
    {
        SandboxModule module;
        auto          document = std::make_shared<ConfigDocument>();
        SandboxProjectTestAccess::PrepareSource(module, document);
        WorldConfigPanel panel(nullptr, {}, "Config");
        panel.SetDocument(document.get());
        panel.ArrangeIfNeeded({0, 0, 600, 400});
        EXPECT_FALSE(document->IsDirty());
        const auto         rect = panel.CheckRect(0);
        ui::UIPointerEvent down;
        down.action = ui::UIPointerAction::DOWN;
        down.x      = (rect.left + rect.right) * 0.5F;
        down.y      = (rect.top + rect.bottom) * 0.5F;
        panel.OnPointerEvent(down);
        EXPECT_FALSE(document->present);
        EXPECT_FALSE(document->IsDirty());
        EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 0U);
        SandboxProjectTestAccess::QueueSave(module);
        SandboxProjectTestAccess::QueuePlay(module);
        EXPECT_EQ(document->saves, 0);
        EXPECT_EQ(document->plays, 0);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_TRUE(document->saved);
        EXPECT_TRUE(document->played);
        EXPECT_EQ(document->saves, 1);
        EXPECT_EQ(document->plays, 1);
        EXPECT_EQ(EditorCore::GetCommandService().GetUndoCount(), 1U);
        SandboxProjectTestAccess::StopPlay(module);
        ASSERT_TRUE(EditorCore::GetCommandService().RequestUndo());
        EXPECT_TRUE(document->present);
        SandboxProjectTestAccess::Drain(module);
        EXPECT_FALSE(document->present);
        ASSERT_TRUE(EditorCore::GetCommandService().RequestRedo());
        SandboxProjectTestAccess::Drain(module);
        EXPECT_TRUE(document->enabled);
    }
    EditorCore::Shutdown();
}

