#include <gtest/gtest.h>
#include <usd/UsdSceneStage.h>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <sstream>

namespace {
    namespace fs = std::filesystem;
    using namespace sky;
    using namespace sky::usd;

    std::string ReadTextFile(const fs::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    class UsdSceneStageTest : public testing::Test {
    protected:
        void SetUp() override
        {
            root = fs::temp_directory_path() / ("sky-usd-core-test-" + Uuid::Create().ToString());
            ASSERT_TRUE(fs::create_directories(root));
        }
        void TearDown() override
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        fs::path root;
    };

    TEST_F(UsdSceneStageTest, AssemblyRootAndBaseLayerPreventRootShadowing)
    {
        const fs::path                scenePath = root / "scene.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // Default Create produces an Assembly Root referencing layers/scene/base.usda and targets base.usda.
        const auto subs = stage->GetSubLayers();
        ASSERT_EQ(subs.size(), 1u);
        EXPECT_EQ(subs[0], "layers/scene/base.usda");
        EXPECT_NE(stage->GetEditTargetLayerPath().find("base.usda"), std::string::npos);

        const std::string baseHeader = ReadTextFile(root / "layers/scene/base.usda");
        EXPECT_TRUE(UsdSceneStage::IsSubLayerHeader(baseHeader));

        const Uuid  actorId = Uuid::Create();
        std::string primPath;
        ASSERT_TRUE(stage->CreatePrim("", "Hero", "Xform", actorId, primPath));
        EXPECT_EQ(primPath, "/World/Hero");
        ASSERT_TRUE(stage->SetTranslate(primPath, {1.0F, 2.0F, 3.0F}));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:SimpleRotateComponent:Speed", 3.5F));
        ASSERT_TRUE(stage->Save());

        // Root layer remains a clean assembly manifest; no prim opinions leak into it.
        const std::string rootText = ReadTextFile(scenePath);
        EXPECT_EQ(rootText.find("Hero"), std::string::npos);
        EXPECT_NE(rootText.find("layers/scene/base.usda"), std::string::npos);

        // Reopen defaults editLayer to the strongest sublayer (base.usda), so new stronger sublayers override cleanly.
        stage.reset();
        ASSERT_TRUE(UsdSceneStage::Open(scenePath.string(), stage));
        EXPECT_NE(stage->GetEditTargetLayerPath().find("base.usda"), std::string::npos);

        ASSERT_TRUE(stage->AddSubLayer("layers/scene/agent_a.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/scene/agent_a.usda"));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:SimpleRotateComponent:Speed", 9.0F));
        // SaveEditLayer saves only agent_a.usda without saving dirty root layer yet.
        ASSERT_TRUE(stage->SaveEditLayer());
        EXPECT_FALSE(stage->IsLayerDirty("layers/scene/agent_a.usda"));
        EXPECT_TRUE(stage->IsLayerDirty(scenePath.string()));
        ASSERT_TRUE(stage->Save());

        UsdAttributeInfo speedAttr;
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:comp:SimpleRotateComponent:Speed", speedAttr));
        EXPECT_TRUE(speedAttr.exists);
        EXPECT_FLOAT_EQ(std::get<float>(speedAttr.value), 9.0F);
    }

    TEST_F(UsdSceneStageTest, SublayerCollaborationClearPruningAndConflictReload)
    {
        const fs::path                scenePath = root / "collab.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        std::string propPath;
        ASSERT_TRUE(stage->CreatePrim("", "Crate", "Xform", Uuid::Create(), propPath));
        ASSERT_TRUE(stage->SetTranslate(propPath, {0.0F, 0.0F, 0.0F}));
        ASSERT_TRUE(stage->SetAttribute(propPath, "sky:comp:SimpleRotate:Speed", 1.0F));
        ASSERT_TRUE(stage->Save());

        ASSERT_TRUE(stage->AddSubLayer("layers/collab/agent_a.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/collab/agent_a.usda"));
        ASSERT_TRUE(stage->SetAttribute(propPath, "sky:comp:SimpleRotate:Speed", 5.0F));
        ASSERT_TRUE(stage->Save());

        UsdAttributeInfo attr;
        ASSERT_TRUE(stage->ReadAttribute(propPath, "sky:comp:SimpleRotate:Speed", attr));
        EXPECT_TRUE(attr.exists);
        EXPECT_TRUE(attr.authoredInEditLayer);
        EXPECT_FLOAT_EQ(std::get<float>(attr.value), 5.0F);

        // Clearing removes the attribute spec and prunes empty over ancestors for clean git diffs.
        ASSERT_TRUE(stage->ClearAttribute(propPath, "sky:comp:SimpleRotate:Speed"));
        ASSERT_TRUE(stage->SaveEditLayer());
        const std::string agentAText = ReadTextFile(root / "layers/collab/agent_a.usda");
        EXPECT_EQ(agentAText.find("Crate"), std::string::npos);
        EXPECT_EQ(agentAText.find("Speed"), std::string::npos);

        ASSERT_TRUE(stage->ReadAttribute(propPath, "sky:comp:SimpleRotate:Speed", attr));
        EXPECT_TRUE(attr.exists);
        EXPECT_FALSE(attr.authoredInEditLayer);
        EXPECT_FLOAT_EQ(std::get<float>(attr.value), 1.0F);

        // External write to agent_b.usda reloads cleanly, while an unsaved local edit in agent_a.usda is flagged as skipped.
        ASSERT_TRUE(stage->AddSubLayer("layers/collab/agent_b.usda", true));
        ASSERT_TRUE(stage->Save());
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/collab/agent_a.usda"));
        ASSERT_TRUE(stage->SetAttribute(propPath, "sky:test:localUnsaved", 42));
        {
            std::ofstream out(root / "layers/collab/agent_b.usda", std::ios::binary | std::ios::trunc);
            out << "#usda 1.0\n(\n    customLayerData = {\n        string skyRole = \"sublayer\"\n    }\n)\n\n"
                   "over \"World\"\n{\n    over \"Crate\"\n    {\n        custom float sky:comp:SimpleRotate:Speed = 9.25\n    }\n}\n";
        }
        UsdReloadResult reload;
        ASSERT_TRUE(stage->ReloadExternalChanges(reload));
        EXPECT_TRUE(reload.changed);
        EXPECT_EQ(reload.skippedDirtyLayers.size(), 1u);
        ASSERT_TRUE(stage->ReadAttribute(propPath, "sky:comp:SimpleRotate:Speed", attr));
        EXPECT_FLOAT_EQ(std::get<float>(attr.value), 9.25F);
    }

    TEST_F(UsdSceneStageTest, CrossLayerDuplicateRemoveStableRenameAndDeterministicUuid)
    {
        const fs::path                scenePath = root / "multi.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // Base defines Crate with scale and attrA.
        std::string cratePath;
        ASSERT_TRUE(stage->CreatePrim("", "Crate", "Xform", Uuid::Create(), cratePath));
        ASSERT_TRUE(stage->SetScale(cratePath, {2.0F, 2.0F, 2.0F}));
        ASSERT_TRUE(stage->SetAttribute(cratePath, "sky:test:fromBase", std::string("baseVal")));
        ASSERT_TRUE(stage->Save());

        // Agent sublayer overrides translate and adds attrB.
        ASSERT_TRUE(stage->AddSubLayer("layers/multi/agent.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/multi/agent.usda"));
        ASSERT_TRUE(stage->SetTranslate(cratePath, {7.0F, 8.0F, 9.0F}));
        ASSERT_TRUE(stage->SetAttribute(cratePath, "sky:test:fromAgent", std::string("agentVal")));

        // Duplicate from agent layer must preserve BOTH base and agent composed attributes.
        const Uuid  dupUuid = Uuid::Create();
        std::string dupPath;
        ASSERT_TRUE(stage->DuplicatePrim(cratePath, "", "CrateCopy", dupUuid, dupPath));
        UsdPrimInfo dupInfo;
        ASSERT_TRUE(stage->ReadPrim(dupPath, dupInfo));
        EXPECT_EQ(dupInfo.uuid, dupUuid);
        EXPECT_NEAR(dupInfo.local.translation.x, 7.0F, 1e-4F);
        EXPECT_NEAR(dupInfo.local.scale.x, 2.0F, 1e-4F);
        UsdAttributeInfo baseAttr, agentAttr;
        ASSERT_TRUE(stage->ReadAttribute(dupPath, "sky:test:fromBase", baseAttr));
        ASSERT_TRUE(stage->ReadAttribute(dupPath, "sky:test:fromAgent", agentAttr));
        EXPECT_EQ(std::get<std::string>(baseAttr.value), "baseVal");
        EXPECT_EQ(std::get<std::string>(agentAttr.value), "agentVal");

        // Stable rename authors sky:displayName without breaking Sdf path so collaborator overrides stay intact.
        std::string renamedPath;
        ASSERT_TRUE(stage->RenamePrim(cratePath, "Metal Crate", renamedPath));
        EXPECT_EQ(renamedPath, cratePath);
        UsdPrimInfo renamedInfo;
        ASSERT_TRUE(stage->ReadPrim(cratePath, renamedInfo));
        EXPECT_EQ(renamedInfo.name, "Metal Crate");

        // Removing a prim defined in weaker base layer deactivates it (does not resurrect base layer).
        ASSERT_TRUE(stage->RemovePrim(cratePath));
        EXPECT_EQ(stage->FindPrimPathByUuid(renamedInfo.uuid), "");
        ASSERT_TRUE(stage->ClearPrimActive(cratePath));
        EXPECT_EQ(stage->FindPrimPathByUuid(renamedInfo.uuid), cratePath);

        // External USD without sky:uuid gets identical SHA-256 derived UUID across opens without dirtying the layer.
        const fs::path extPath = root / "external.usda";
        {
            std::ofstream out(extPath, std::ios::binary | std::ios::trunc);
            out << "#usda 1.0\n(\n    defaultPrim = \"World\"\n)\n\ndef Xform \"World\"\n{\n    def Xform \"Prop\" {}\n}\n";
        }
        std::unique_ptr<UsdSceneStage> ext1, ext2;
        ASSERT_TRUE(UsdSceneStage::Open(extPath.string(), ext1));
        ASSERT_TRUE(UsdSceneStage::Open(extPath.string(), ext2));
        EXPECT_FALSE(ext1->IsDirty());
        const auto prims1 = ext1->CollectPrims();
        const auto prims2 = ext2->CollectPrims();
        ASSERT_EQ(prims1.size(), 1u);
        ASSERT_EQ(prims2.size(), 1u);
        EXPECT_EQ(prims1[0].uuid, prims2[0].uuid);
        EXPECT_EQ(prims1[0].uuid, DeriveDeterministicPrimUuid("/World/Prop"));
    }

    TEST_F(UsdSceneStageTest, RejectsInvalidSublayerPathsSelfDuplicateMissingReparentAndNonFiniteParams)
    {
        const fs::path                 scenePath = root / "guard.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        // Sublayer paths must be relative and stay inside the scene directory.
        EXPECT_FALSE(stage->AddSubLayer("../escape.usda", true));
        EXPECT_FALSE(stage->AddSubLayer("/tmp/absolute.usda", true));
        ASSERT_TRUE(stage->AddSubLayer("./layers/guard/agent.usda", true));
        const auto subs = stage->GetSubLayers();
        ASSERT_EQ(subs.size(), 2u);
        EXPECT_EQ(subs[0], "layers/guard/agent.usda");

        // Duplicate into own subtree must be rejected rather than looping infinitely.
        std::string aPath;
        ASSERT_TRUE(stage->CreatePrim("", "NodeA", "Xform", Uuid::Create(), aPath));
        std::string dupPath;
        EXPECT_FALSE(stage->DuplicatePrim(aPath, aPath, "SelfCopy", Uuid::Create(), dupPath));

        // Reparent under a missing parent must fail cleanly without leaving empty over specs.
        std::string reparentOut;
        EXPECT_FALSE(stage->ReparentPrim(aPath, "/World/DoesNotExist", reparentOut));

        // Non-finite / out-of-range camera and distant light values must be rejected.
        const float nan = std::numeric_limits<float>::quiet_NaN();
        const float inf = std::numeric_limits<float>::infinity();
        std::string camPath;
        ASSERT_TRUE(stage->CreatePrim("", "Cam", "Camera", Uuid::Create(), camPath));
        EXPECT_FALSE(stage->SetCamera(camPath, {nan, 1.5F, 0.1F, 100.0F}));
        EXPECT_FALSE(stage->SetCamera(camPath, {60.0F, 1.5F, 0.1F, inf}));

        std::string lightPath;
        ASSERT_TRUE(stage->CreatePrim("", "Sun", "DistantLight", Uuid::Create(), lightPath));
        EXPECT_FALSE(stage->SetDistantLight(lightPath, {{1.0F, 1.0F, 1.0F}, -1.0F}));
        EXPECT_FALSE(stage->SetDistantLight(lightPath, {{nan, 1.0F, 1.0F}, 1.0F}));

        // IsSubLayerHeader must ignore prim-body text outside the layer metadata block.
        EXPECT_FALSE(UsdSceneStage::IsSubLayerHeader(
            "#usda 1.0\n(\n    defaultPrim = \"World\"\n)\ndef Xform \"World\" { custom string note = \"skyRole sublayer\" }\n"));
        std::unique_ptr<UsdSceneStage> memSub;
        ASSERT_TRUE(UsdSceneStage::CreateInMemory("sub.usda", memSub));
        ASSERT_TRUE(memSub->MarkAsSubLayer());
        std::string memText;
        ASSERT_TRUE(memSub->ExportToString(memText));
        EXPECT_TRUE(UsdSceneStage::IsSubLayerHeader(memText));
    }

    TEST_F(UsdSceneStageTest, ExtendedArrayValuesAndPrefixClearHelpers)
    {
        const fs::path                 scenePath = root / "arrays.usda";
        std::unique_ptr<UsdSceneStage> stage;
        ASSERT_TRUE(UsdSceneStage::Create(scenePath.string(), stage));

        std::string primPath;
        ASSERT_TRUE(stage->CreatePrim("", "Carrier", "Xform", Uuid::Create(), primPath));

        const std::vector<bool>         bools{true, false, true};
        const std::vector<int64_t>      i64s{-10000000000LL, 42LL};
        const std::vector<uint64_t>     u64s{1ULL, 90000000000ULL};
        const std::vector<double>       doubles{1.25, -3.5};
        const std::vector<Vector4>      vec4s{{1.0F, 2.0F, 3.0F, 4.0F}};
        const std::vector<Quaternion>   quats{Quaternion(1.0F, 0.0F, 0.0F, 0.0F)};
        const std::vector<UsdAssetPath> assets{UsdAssetPath{"meshes/a.mesh"}, UsdAssetPath{"meshes/b.mesh"}};

        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:bools", bools));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:i64s", i64s));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:u64s", u64s));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:doubles", doubles));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:vec4s", vec4s));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:quats", quats));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:test:assets", assets));
        ASSERT_TRUE(stage->Save());

        UsdAttributeInfo info;
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:bools", info));
        EXPECT_EQ(std::get<std::vector<bool>>(info.value), bools);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:i64s", info));
        EXPECT_EQ(std::get<std::vector<int64_t>>(info.value), i64s);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:u64s", info));
        EXPECT_EQ(std::get<std::vector<uint64_t>>(info.value), u64s);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:doubles", info));
        EXPECT_EQ(std::get<std::vector<double>>(info.value), doubles);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:vec4s", info));
        ASSERT_EQ(std::get<std::vector<Vector4>>(info.value).size(), 1u);
        EXPECT_FLOAT_EQ(std::get<std::vector<Vector4>>(info.value)[0].w, 4.0F);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:quats", info));
        ASSERT_EQ(std::get<std::vector<Quaternion>>(info.value).size(), 1u);
        EXPECT_FLOAT_EQ(std::get<std::vector<Quaternion>>(info.value)[0].w, 1.0F);
        ASSERT_TRUE(stage->ReadAttribute(primPath, "sky:test:assets", info));
        EXPECT_EQ(std::get<std::vector<UsdAssetPath>>(info.value), assets);

        ASSERT_TRUE(stage->AddSubLayer("layers/arrays/agent.usda", true));
        ASSERT_TRUE(stage->SetEditTargetLayer("layers/arrays/agent.usda"));
        EXPECT_FALSE(stage->HasAttributeAuthoredWithPrefix(primPath, "sky:comp:Bag:items:"));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:Bag:items:count", uint32_t(1)));
        ASSERT_TRUE(stage->SetAttribute(primPath, "sky:comp:Bag:items:i0:label", std::string("top")));
        EXPECT_TRUE(stage->HasAttributeAuthoredWithPrefix(primPath, "sky:comp:Bag:items:"));
        ASSERT_TRUE(stage->ClearAttributesWithPrefix(primPath, "sky:comp:Bag:items:"));
        EXPECT_FALSE(stage->HasAttributeAuthoredWithPrefix(primPath, "sky:comp:Bag:items:"));
        ASSERT_TRUE(stage->SaveEditLayer());
        EXPECT_EQ(ReadTextFile(root / "layers/arrays/agent.usda").find("Carrier"), std::string::npos);
    }
} // namespace
