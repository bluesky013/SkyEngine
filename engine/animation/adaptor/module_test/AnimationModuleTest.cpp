#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationInstanceControl.h>
#include <animation/IAnimationPoseContributor.h>
#include <animation/IAnimationPoseQuery.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/assets/AnimationAsset.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationWorldHost.h>
#include <animation/world/SocketAttachmentComponent.h>
#include <aurora/renderer/IRenderer.h>
#include <aurora/renderer/ISkeletalPoseSource.h>
#include <aurora/renderer/ISkeletalRigSource.h>
#include <core/archive/MemoryStreamArchive.h>
#include <filesystem>
#include <framework/application/ModuleManager.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/asset/AssetManager.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <system_error>
#include <vector>
#if ANIMATION_TEST_EDITOR
    #include <editor/core/asset/AssetPreviewProvider.h>
    #include <editor/core/asset/AssetViewData.h>
    #include <editor/core/extension/EditorActionRegistry.h>
    #include <editor/core/extension/EditorExtensionHost.h>
    #include <editor/core/extension/EditorExtensionRegistry.h>
    #include <editor/core/extension/EditorScopeStack.h>
    #include <editor/ui/AssetViewProvider.h>
    #include <editor/widgets/ReflectedFormView.h>
#endif

using namespace sky;
using namespace sky::animation;

namespace {

    class AnimationModuleSession final : public ISystemNotify {
    public:
        AnimationModuleSession()
        {
            Interface<ISystemNotify>::Get()->Register(*this);
        }
        ~AnimationModuleSession() override
        {
            if (manager) {
                EXPECT_TRUE(manager->UnLoadModules());
            }
            AssetExecutor::Get()->WaitForAll();
            if (Interface<ISystemNotify>::Get()->GetApi() == this) {
                Interface<ISystemNotify>::Get()->UnRegister();
            }
        }
        void           SetExit() override {}
        ModuleManager *GetModuleManager() const override { return manager.get(); }
        bool           Start()
        {
            StartArguments arguments;
            arguments.args = {"Animation.ModuleTest"};
            return manager->TopoSort() && manager->LoadModules(arguments) && manager->StartModules();
        }
        std::unique_ptr<ModuleManager> manager = std::make_unique<ModuleManager>();
    };

    class AnimationModuleProducts {
    public:
        ~AnimationModuleProducts()
        {
            AssetExecutor::Get()->WaitForAll();
            if (usesCatalog) {
                AssetManager::Get()->SetSourceCatalog(nullptr);
                AssetDataBase::Get()->Reset();
                AssetDataBase::Get()->SetWorkSpaceFs(nullptr);
            }
            EXPECT_TRUE(AssetManager::Get()->ResetRuntimeState());
            sources.Reset(nullptr);
            products.Reset(nullptr);
            if (!directory.empty()) {
                std::error_code error;
                std::filesystem::remove_all(directory, error);
                EXPECT_FALSE(error) << error.message();
            }
        }

        bool Init()
        {
            AssetExecutor::Get()->WaitForAll();
            if (!AssetManager::Get()->ResetRuntimeState()) {
                return false;
            }
            std::error_code error;
            const auto      temporary = std::filesystem::temp_directory_path(error);
            if (error) {
                return false;
            }
            directory = temporary / ("sky-animation-modules-" + Uuid::Create().ToString());
            products  = new NativeFileSystem(FilePath(directory / "products"));
            bundle    = Uuid::Create().ToString();
            AssetManager::Get()->AddAssetProductBundle(new HashedAssetBundle(products, bundle));
            return true;
        }

        void CreateProducts()
        {
            auto      *manager = AssetManager::Get();
            const auto rig     = std::static_pointer_cast<Asset<Skeleton>>(manager->CreateBuildAsset(skeletonId, Name("AuroraSkeleton")));
            ASSERT_NE(rig, nullptr);
            rig->Data().boneData = {{Name(joint.c_str()), INVALID_BONE_ID}};
            rig->Data().refPos.resize(1);
            ASSERT_TRUE(manager->SaveAsset(rig, bundle));

            const auto clip = std::static_pointer_cast<Asset<AnimationClip>>(manager->CreateBuildAsset(clipId, Name("AnimationClip")));
            ASSERT_NE(clip, nullptr);

            AnimationClip srcClip(Name("walk"));
            srcClip.SetFrameRate(30.f);
            srcClip.SetSourceFrameCount(31);
            AnimBoneTrack tr;
            tr.boneName        = Name(joint.c_str());
            tr.position.times  = {0, 30};
            tr.position.values = {{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}};
            ASSERT_TRUE(srcClip.AddTrack(std::move(tr)));

            auto &data = clip->Data();
            ASSERT_TRUE(data.PopulateFromClip(srcClip, skeletonId));
            std::vector<uint8_t> bulk;
            ASSERT_TRUE(data.BuildBulk(bulk));
            clip->AddBulk(bulk.data(), bulk.size());
            clip->AddDependencies(skeletonId);
            ASSERT_TRUE(manager->SaveAsset(clip, bundle));
        }

        void UseSourceCatalog()
        {
            sources       = new NativeFileSystem(FilePath(directory / "sources"));
            auto *catalog = AssetDataBase::Get();
            catalog->SetWorkSpaceFs(sources);
            AssetManager::Get()->SetSourceCatalog(catalog);
            usesCatalog = true;
        }

        std::filesystem::path directory;
        NativeFileSystemPtr   products;
        NativeFileSystemPtr   sources;
        std::string           bundle;
        const Uuid            skeletonId  = Uuid::Create();
        const Uuid            clipId      = Uuid::Create();
        const std::string     joint       = Uuid::Create().ToString();
        bool                  usesCatalog = false;
    };

} // namespace

TEST(AnimationModules, CpuWorldEvaluatesProductAssetsWithoutRendererAndRetainsResultsAfterShutdown)
{
    AnimationModuleSession session;
    ASSERT_EQ(Interface<aurora::IRendererProvider>::Get()->GetApi(), nullptr);
    ASSERT_TRUE(session.manager->RegisterModule({"Animation.World", {"Animation.GraphAssets"}}));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.manager->IsModuleInitialized("Aurora.Render"));
    EXPECT_FALSE(session.manager->IsModuleInitialized("Aurora.Metadata"));

    AnimationModuleProducts products;
    ASSERT_TRUE(products.Init());
    ASSERT_NO_FATAL_FAILURE(products.CreateProducts());

    auto *clips     = Interface<IAnimationClipSource>::Get()->GetApi();
    auto *rigs      = Interface<IAnimationSkeletonSource>::Get()->GetApi();
    auto *rigSource = Interface<aurora::ISkeletalRigSource>::Get()->GetApi();
    auto *query     = Interface<IAnimationPoseQuery>::Get()->GetApi();
    ASSERT_NE(clips, nullptr);
    ASSERT_NE(rigs, nullptr);
    ASSERT_NE(rigSource, nullptr);
    ASSERT_NE(query, nullptr);

    auto clipRequest = clips->Request(products.clipId);
    auto rigRequest  = rigs->Request(products.skeletonId);
    AssetExecutor::Get()->WaitForAll();
    auto clipResult = clipRequest.Poll();
    auto rigResult  = rigRequest.Poll();
    ASSERT_EQ(clipResult.state, AnimationSourceState::Ready) << clipResult.status.message;
    ASSERT_EQ(rigResult.state, AnimationSourceState::Ready) << rigResult.status.message;
    const auto rigLayout = rigSource->ResolveRig(products.skeletonId);
    ASSERT_EQ(rigLayout.state, aurora::SkeletalPoseState::Ready) << rigLayout.diagnostic;
    EXPECT_EQ(rigLayout.version.layout, rigResult.version.layout);

    WorldPtr  world = World::CreateWorld();
    WorldDesc desc;
    desc.subSystems.push_back({Name(ANIMATION_WORLD_SYSTEM), {}, true});
    ASSERT_TRUE(world->Build(desc));

    auto                  *actor     = world->CreateActor();
    auto                  *component = actor->AddComponent<AnimationComponent>();
    AnimationComponentData settings;
    settings.skeleton = products.skeletonId;
    settings.clip     = products.clipId;
    settings.loop     = false;
    ASSERT_TRUE(component->SetConfig(settings));

    for (int pass = 0; pass < 3; ++pass) {
        world->Tick(0.f);
        AssetExecutor::Get()->WaitForAll();
    }

    auto *control = Interface<IAnimationInstanceControl>::Get()->GetApi();
    auto *poses   = Interface<aurora::ISkeletalPoseSource>::Get()->GetApi();
    ASSERT_NE(control, nullptr);
    ASSERT_NE(poses, nullptr);
    const auto bound = control->Find(world.Get(), actor->GetUuid());
    ASSERT_EQ(bound.state, AnimationSourceState::Ready) << bound.diagnostic.message;

    world->StartSimulation();
    world->Tick(0.5f);
    const auto pose = poses->Describe(world.Get(), actor->GetUuid());
    ASSERT_EQ(pose.state, aurora::SkeletalPoseState::Ready) << pose.diagnostic;
    ASSERT_EQ(pose.models.size(), 1u);
    EXPECT_NEAR(pose.models.front()[3].x, 2.f, 1e-4f);

    const auto boneQ = query->QueryBoneTransform(world.Get(), actor->GetUuid(), Name(products.joint.c_str()));
    ASSERT_TRUE(boneQ.status);
    EXPECT_NEAR(boneQ.modelMatrix[3].x, 2.f, 1e-4f);

    ASSERT_TRUE(session.manager->UnLoadModules());
    session.manager.reset();
    EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::ISkeletalRigSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationInstanceControl>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationPoseQuery>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::ISkeletalPoseSource>::Get()->GetApi(), nullptr);
}

#if ANIMATION_TEST_COOK
TEST(AnimationModules, MetadataOnlyCookBuildsSkeletonAnimClipAndGraphWithoutRuntimeServices)
{
    AnimationModuleSession session;
    ASSERT_TRUE(session.manager->RegisterModule({"Animation.Builder", {"Animation.GraphAssets"}}));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.manager->IsModuleInitialized("Animation.World"));
    EXPECT_FALSE(session.manager->IsModuleInitialized("Aurora.Render"));

    AnimationModuleProducts products;
    ASSERT_TRUE(products.Init());
    products.UseSourceCatalog();

    const auto writeSource = [&](const std::string &path, const void *data, size_t size) {
        const auto file = products.sources->CreateOrOpenFile(path);
        if (!file)
            return false;
        const auto output = file->WriteAsArchive();
        if (!output || !output->SaveRaw(static_cast<const char *>(data), size))
            return false;
        output->Flush();
        return true;
    };

    const auto cook = [&](const AssetSourcePtr &info, const std::string &extension) {
        auto *builder = AssetBuilderManager::Get()->QueryBuilder(extension);
        ASSERT_NE(builder, nullptr);
        AssetBuildRequest request;
        request.file      = products.sources->OpenFile(info->path);
        request.assetInfo = info;
        request.bundle = request.target = products.bundle;
        AssetBuildResult result{};
        builder->Request(request, result);
        ASSERT_EQ(result.retCode, AssetBuildRetCode::SUCCESS) << result.error;
    };

    const auto skeletonText = "{\"bones\":[{\"name\":\"" + products.joint + "\",\"parent\":-1}]}";
    ASSERT_TRUE(writeSource("rig.skeleton", skeletonText.data(), skeletonText.size()));
    auto      *catalog  = AssetDataBase::Get();
    const auto skeleton = catalog->RegisterAsset("rig.skeleton", false);
    ASSERT_NE(skeleton, nullptr);
    ASSERT_NO_FATAL_FAILURE(cook(skeleton, ".skeleton"));

    AnimationClip clipSrc(Name("motion"));
    clipSrc.SetFrameRate(30.f);
    clipSrc.SetSourceFrameCount(31);
    AnimBoneTrack tr;
    tr.boneName        = Name(products.joint.c_str());
    tr.position.times  = {0, 30};
    tr.position.values = {{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}};
    ASSERT_TRUE(clipSrc.AddTrack(std::move(tr)));
    std::string animText;
    ASSERT_TRUE(WriteAnimJsonSource(clipSrc, skeleton->uuid, {}, animText));
    ASSERT_TRUE(writeSource("motion.anim", animText.data(), animText.size()));
    const auto clip = catalog->RegisterAsset("motion.anim", false);
    ASSERT_NE(clip, nullptr);
    ASSERT_NO_FATAL_FAILURE(cook(clip, ".anim"));

    ASSERT_TRUE(writeSource("motion.graph", "{}", 2));
    const auto graph = catalog->RegisterAsset("motion.graph", false);
    ASSERT_NE(graph, nullptr);

    GraphSource graphSource;
    graphSource.definition.document = graph->uuid;
    graphSource.definition.skeleton = skeleton->uuid;
    GraphNode clipNode;
    clipNode.id   = Uuid::Create();
    clipNode.kind = GraphNodeKind::Clip;
    clipNode.clip = clip->uuid;
    GraphNode outputNode;
    outputNode.id                 = Uuid::Create();
    outputNode.kind               = GraphNodeKind::Output;
    graphSource.definition.output = outputNode.id;
    graphSource.definition.nodes  = {clipNode, outputNode};
    graphSource.definition.links  = {{Uuid::Create(), clipNode.id, GraphPin::Result, outputNode.id, GraphPin::Pose}};
    std::string graphText;
    ASSERT_TRUE(WriteGraphSource(graphSource, graphText));
    ASSERT_TRUE(writeSource("motion.graph", graphText.data(), graphText.size()));
    ASSERT_NO_FATAL_FAILURE(cook(graph, ".graph"));

    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name(ANIMATION_WORLD_SYSTEM)));
}
#endif
