//
// Created on 2026/09/21.
//

#include <algorithm>
#include <editor/core/document/DocumentService.h>
#include <editor/core/document/SceneDocument.h>
#include <gtest/gtest.h>
#include <string>
#include <utility>

namespace sky::editor {
    namespace {

        class StringDocument : public Document {
        public:
            explicit StringDocument(std::string assetId) : Document("mem://" + assetId), assetId(std::move(assetId))
            {
            }

            bool Load() override
            {
                content = "loaded:" + assetId;
                ClearDirty();
                return true;
            }

            bool Save() override
            {
                saved = content;
                ClearDirty();
                return true;
            }

            const std::string &GetAssetId() const
            {
                return assetId;
            }

            std::string content;
            std::string saved;

        private:
            std::string assetId;
        };

    } // namespace

    TEST(DocumentServiceTest, OpenFindClose)
    {
        DocumentService service;
        service.RegisterFactory("txt", [](const std::string &assetId) -> DocumentPtr {
            auto document = std::make_shared<StringDocument>(assetId);
            document->Load();
            return document;
        });

        Document *opened = service.Open("asset/a", "txt");
        ASSERT_NE(opened, nullptr);
        EXPECT_EQ(service.Find("asset/a"), opened);
        EXPECT_EQ(service.GetDocuments().size(), 1u);

        // Reopening returns the same instance.
        EXPECT_EQ(service.Open("asset/a", "txt"), opened);
        EXPECT_EQ(service.GetDocuments().size(), 1u);

        EXPECT_TRUE(service.Close("asset/a"));
        EXPECT_EQ(service.Find("asset/a"), nullptr);
        EXPECT_TRUE(service.GetDocuments().empty());
    }

    TEST(DocumentServiceTest, DirtyAndSave)
    {
        DocumentService service;
        service.RegisterFactory("txt", [](const std::string &assetId) -> DocumentPtr {
            auto document = std::make_shared<StringDocument>(assetId);
            document->Load();
            return document;
        });

        Document *document = service.Open("b", "txt");
        ASSERT_NE(document, nullptr);
        EXPECT_FALSE(document->IsDirty());

        document->MarkDirty();
        EXPECT_TRUE(document->IsDirty());

        EXPECT_TRUE(document->Save());
        EXPECT_FALSE(document->IsDirty());
    }

    TEST(DocumentServiceTest, UnknownTypeReturnsNull)
    {
        DocumentService service;
        EXPECT_EQ(service.Open("a", "unknown"), nullptr);
        EXPECT_EQ(service.Find("a"), nullptr);
    }

} // namespace sky::editor

namespace sky::editor {
    namespace {
        class TestSceneDocument final : public SceneDocument {
        public:
            explicit TestSceneDocument(std::string path, int &loads) : SceneDocument(std::move(path)), loads(loads)
            {
            }
            bool Load() override
            {
                ++loads;
                if (GetPath() == "bad")
                    return false;
                world = World::CreateWorld();
                return true;
            }
            World *GetWorld() const override
            {
                return world.Get();
            }
            WorldPtr CreatePlayWorld() override
            {
                return {};
            }
            const std::string &GetLastError() const override
            {
                return error;
            }

        private:
            WorldPtr    world;
            int        &loads;
            std::string error = "Invalid test scene source";
        };
        class TestPreparedScene final : public PreparedSceneDocument {
        public:
            explicit TestPreparedScene(int &loads, std::string profile = {})
                : PreparedSceneDocument({"validated source"}, "initial source bytes", std::move(profile)), loads(loads)
            {
            }
            bool Commit(const SceneDocumentOpenContext &context, std::shared_ptr<SceneDocument> &out, std::string &error) override
            {
                auto document = std::make_shared<TestSceneDocument>(context.path, loads);
                if (!document->Load()) {
                    error = document->GetLastError();
                    return false;
                }
                out = std::move(document);
                error.clear();
                return true;
            }

        private:
            int &loads;
        };
        class SceneDocumentServiceTest : public testing::Test {
        protected:
            void SetUp() override
            {
                ASSERT_TRUE(
                    SceneDocumentBackendRegistry::Get()->Register(".testscene", "scene-test", [this](const SceneDocumentOpenContext &context) {
                        return std::make_shared<TestSceneDocument>(context.path, loads);
                    }));
            }
            void TearDown() override
            {
                EXPECT_TRUE(SceneDocumentBackendRegistry::Get()->Unregister(".testscene", "scene-test"));
            }
            int loads = 0;
        };
    } // namespace

    TEST_F(SceneDocumentServiceTest, SourceWorkspaceAndProfileDefineDocumentOwnership)
    {
        DocumentService          service;
        SceneDocumentOpenContext context;
        context.sourceId         = Uuid::CreateWithSeed(43);
        context.projectDirectory = "project";
        context.path             = "first.world";
        context.workspaceId      = "task-a";
        context.profileId        = "static";
        std::string error;
        const auto  first = service.OpenScene(context, ".testscene", error);
        ASSERT_TRUE(first);
        EXPECT_EQ(first->AsSceneDocument(), first.get());
        EXPECT_TRUE(error.empty());
        context.path = "renamed.world";
        EXPECT_EQ(service.OpenScene(context, ".testscene", error), first);
        EXPECT_EQ(loads, 1);
        context.workspaceId = "task-b";
        const auto second   = service.OpenScene(context, ".testscene", error);
        ASSERT_TRUE(second);
        EXPECT_NE(first, second);
        context.profileId = "other-profile";
        EXPECT_NE(service.OpenScene(context, ".testscene", error), second);
        EXPECT_EQ(loads, 3);
        EXPECT_EQ(service.GetDocuments().size(), 3U);
        EXPECT_TRUE(service.CloseScene(context, ".testscene"));
        EXPECT_FALSE(service.FindScene(context, ".testscene"));
        service.CloseAll();
        EXPECT_TRUE(service.GetDocuments().empty());
    }

    TEST_F(SceneDocumentServiceTest, FailedLoadDoesNotEnterCacheAndPreservesDiagnostic)
    {
        DocumentService          service;
        SceneDocumentOpenContext context;
        context.path = "bad";
        std::string error;
        EXPECT_FALSE(service.OpenScene(context, ".testscene", error));
        EXPECT_EQ(error, "Invalid test scene source");
        EXPECT_FALSE(service.FindScene(context, ".testscene"));
        EXPECT_TRUE(service.GetDocuments().empty());
        EXPECT_FALSE(service.OpenScene(context, ".unknown", error));
        EXPECT_FALSE(error.empty());
    }

    TEST_F(SceneDocumentServiceTest, BackendRegistrationRejectsReplacementAndWrongOwnerRemoval)
    {
        auto *registry = SceneDocumentBackendRegistry::Get();
        EXPECT_TRUE(registry->Has(".testscene"));
        EXPECT_FALSE(
            registry->Register(".testscene", "another-owner", [](const SceneDocumentOpenContext &) { return std::shared_ptr<SceneDocument>{}; }));
        EXPECT_FALSE(registry->Unregister(".testscene", "another-owner"));
        const auto extensions = registry->GetExtensions();
        EXPECT_NE(std::find(extensions.begin(), extensions.end(), ".testscene"), extensions.end());
    }

    TEST_F(SceneDocumentServiceTest, DefaultCapabilitiesNeverFallBackToMutableWorldEditing)
    {
        auto                document = std::make_shared<TestSceneDocument>("source", loads);
        SceneTransformState state;
        EXPECT_TRUE(document->IsReadOnly());
        EXPECT_FALSE(document->AllowsStructuralEditing());
        EXPECT_FALSE(document->AllowsDirectWorldEditing());
        EXPECT_FALSE(document->AllowsWorldConfiguration());
        EXPECT_FALSE(document->CanEditTransform({}, SceneTransformOperation::TRANSLATE));
        EXPECT_FALSE(document->MakeTransformCommand(state, {}));
        EXPECT_FALSE(document->MakeClearTransformCommand(state));
        EXPECT_FALSE(document->PreviewTransform(state, {}));
        EXPECT_FALSE(document->CancelTransformPreview(state, {}));
        EXPECT_EQ(document->GetPropertySource(), nullptr);
        EXPECT_TRUE(document->GetLayerPaths().empty());
    }
} // namespace sky::editor

namespace sky::editor {
    TEST(ScenePreparationTest, RegistrationLifetimeAndOwnerProtectOutstandingPreparedWork)
    {
        auto      *registry = SceneDocumentBackendRegistry::Get();
        int        loads    = 0;
        const auto open     = [&](const SceneDocumentOpenContext &context) { return std::make_shared<TestSceneDocument>(context.path, loads); };
        const auto prepare  = [&](const SceneDocumentCreateRequest &, std::vector<std::string> &, std::string &) {
            return std::make_shared<TestPreparedScene>(loads);
        };
        ASSERT_TRUE(registry->Register(".preparedscene", "owner-a", open, prepare));
        struct Cleanup {
            ~Cleanup()
            {
                SceneDocumentBackendRegistry::Get()->Unregister(".preparedscene", "owner-a");
                SceneDocumentBackendRegistry::Get()->Unregister(".preparedscene", "owner-b");
            }
        } cleanup;
        EXPECT_TRUE(registry->CanCreate(".preparedscene"));
        std::vector<std::string> report;
        std::string              error;
        auto                     pending = registry->Prepare(".preparedscene", {"project", "new.preparedscene", {}}, report, error);
        ASSERT_NE(pending, nullptr);
        EXPECT_EQ(report, std::vector<std::string>{"validated source"});
        EXPECT_EQ(pending->GetInitialSourceBytes(), "initial source bytes");
        EXPECT_TRUE(pending->GetDefaultProfile().empty());
        EXPECT_EQ(loads, 0);
        EXPECT_FALSE(registry->Unregister(".preparedscene", "wrong-owner"));
        SceneDocumentOpenContext       context{Uuid::Create(), "project", "new.preparedscene", "workspace", "profile"};
        std::shared_ptr<SceneDocument> document;
        ASSERT_TRUE(pending->Commit(context, document, error));
        ASSERT_NE(document, nullptr);
        EXPECT_EQ(loads, 1);
        ASSERT_TRUE(registry->Unregister(".preparedscene", "owner-a"));
        ASSERT_TRUE(registry->Register(".preparedscene", "owner-b", open, prepare));
        const auto preserved = document;
        EXPECT_FALSE(pending->Commit(context, document, error));
        EXPECT_EQ(document, preserved);
        EXPECT_EQ(loads, 1);
        EXPECT_FALSE(error.empty());
    }

    TEST(ScenePreparationTest, BackendOwnsDefaultProfileAndRejectsPreparationDrift)
    {
        auto       *registry        = SceneDocumentBackendRegistry::Get();
        int         loads           = 0;
        std::string preparedProfile = "backend-profile";
        const auto  open = [&](const SceneDocumentOpenContext &context) { return std::make_shared<TestSceneDocument>(context.path, loads); };
        ASSERT_TRUE(registry->Register(
            ".profile-scene", "profile-owner", open,
            [&](const SceneDocumentCreateRequest &, std::vector<std::string> &, std::string &) {
                return std::make_shared<TestPreparedScene>(loads, preparedProfile);
            },
            "backend-profile"));
        struct Cleanup {
            ~Cleanup()
            {
                SceneDocumentBackendRegistry::Get()->Unregister(".profile-scene", "profile-owner");
            }
        } cleanup;
        EXPECT_EQ(registry->GetDefaultProfile(".profile-scene"), "backend-profile");
        EXPECT_TRUE(registry->GetDefaultProfile(".unknown-scene").empty());
        std::vector<std::string> report;
        std::string              error;
        const auto               prepared = registry->Prepare(".profile-scene", {}, report, error);
        ASSERT_NE(prepared, nullptr) << error;
        EXPECT_EQ(prepared->GetDefaultProfile(), registry->GetDefaultProfile(".profile-scene"));
        EXPECT_EQ(prepared->GetInitialSourceBytes(), "initial source bytes");
        preparedProfile = "different-profile";
        EXPECT_EQ(registry->Prepare(".profile-scene", {}, report, error), nullptr);
        EXPECT_NE(error.find("default profile"), std::string::npos);
        EXPECT_EQ(loads, 0);
    }

    TEST(ScenePreparationTest, FailurePreservesCompleteReportAndAdoptionDoesNotReloadOrOverwrite)
    {
        auto      *registry = SceneDocumentBackendRegistry::Get();
        int        loads    = 0;
        const auto open     = [&](const SceneDocumentOpenContext &context) { return std::make_shared<TestSceneDocument>(context.path, loads); };
        ASSERT_TRUE(registry->Register(
            ".preparedscene", "prepare-test", open,
            [](const SceneDocumentCreateRequest &, std::vector<std::string> &report, std::string &error) -> std::shared_ptr<PreparedSceneDocument> {
                report = {"unsupported component", "unsupported subsystem"};
                error  = "migration rejected";
                return {};
            }));
        struct Cleanup {
            ~Cleanup()
            {
                SceneDocumentBackendRegistry::Get()->Unregister(".preparedscene", "prepare-test");
            }
        } cleanup;
        std::vector<std::string> report;
        std::string              error;
        EXPECT_EQ(registry->Prepare(".preparedscene", {}, report, error), nullptr);
        EXPECT_EQ(report.size(), 2U);
        EXPECT_EQ(error, "migration rejected");
        SceneDocumentOpenContext context{Uuid::Create(), "project", "ready.preparedscene", "workspace", "profile"};
        auto                     document = std::make_shared<TestSceneDocument>(context.path, loads);
        ASSERT_TRUE(document->Load());
        DocumentService documents;
        ASSERT_TRUE(documents.AdoptScene(context, ".preparedscene", document, error));
        EXPECT_EQ(documents.OpenScene(context, ".preparedscene", error), document);
        EXPECT_EQ(loads, 1);
        auto replacement = std::make_shared<TestSceneDocument>(context.path, loads);
        ASSERT_TRUE(replacement->Load());
        EXPECT_FALSE(documents.AdoptScene(context, ".preparedscene", replacement, error));
        EXPECT_EQ(documents.FindScene(context, ".preparedscene"), document);
        EXPECT_EQ(documents.GetDocuments().size(), 1U);
        context.path = "different.preparedscene";
        EXPECT_FALSE(documents.AdoptScene(context, ".preparedscene", document, error));
    }
} // namespace sky::editor
