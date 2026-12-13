#include <animation/IAnimationClipSource.h>
#include <animation/IAnimationInstanceControl.h>
#include <animation/IAnimationPoseContributor.h>
#include <animation/IAnimationSkeletonSource.h>
#include <animation/assets/AnimationAsset.h>
#include <animation/assets/GraphAsset.h>
#include <animation/assets/SkeletonAsset.h>
#include <animation/world/AnimationComponent.h>
#include <animation/world/AnimationWorldHost.h>
#include <aurora/renderer/IRenderer.h>
#include <aurora/renderer/ISkeletalPoseSource.h>
#include <core/archive/MemoryStreamArchive.h>
#include <cstddef>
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
#include <utility>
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
        void SetExit() override
        {
        }
        ModuleManager *GetModuleManager() const override
        {
            return manager.get();
        }
        bool Start()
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
            auto &data            = clip->Data();
            data.name             = Uuid::Create().ToString();
            data.frameRate        = 30.f;
            data.sourceFrameCount = 31;
            data.skeleton         = skeletonId;
            AnimNodeChannelData channel;
            channel.name           = joint;
            channel.position.times = {0, 30};
            channel.position.keys  = {{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}};
            data.nodeChannels.push_back(channel);
            ASSERT_TRUE(data.PrepareSource());
            const auto bulk = data.BuildBulk();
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

    class ConflictingClipSource final : public IAnimationClipSource {
    public:
        AnimationSourceRequest<AnimationClip> Request(const Uuid &) override
        {
            return {};
        }
    };
    class ConflictingSkeletonSource final : public IAnimationSkeletonSource {
    public:
        AnimationSourceRequest<Skeleton> Request(const Uuid &) override
        {
            return {};
        }
    };
    template <class API>
    class ScopedAnimationSource {
    public:
        explicit ScopedAnimationSource(API &source) : owner(&source)
        {
            Interface<API>::Get()->Register(source);
        }
        ~ScopedAnimationSource()
        {
            if (Interface<API>::Get()->GetApi() == owner) {
                Interface<API>::Get()->UnRegister();
            }
        }

    private:
        API *owner;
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
    auto *clips = Interface<IAnimationClipSource>::Get()->GetApi();
    auto *rigs  = Interface<IAnimationSkeletonSource>::Get()->GetApi();
    ASSERT_NE(clips, nullptr);
    ASSERT_NE(rigs, nullptr);
    auto clipRequest = clips->Request(products.clipId);
    auto rigRequest  = rigs->Request(products.skeletonId);
    AssetExecutor::Get()->WaitForAll();
    auto clipResult = clipRequest.Poll();
    auto rigResult  = rigRequest.Poll();
    ASSERT_EQ(clipResult.state, AnimationSourceState::Ready) << clipResult.status.message;
    ASSERT_EQ(rigResult.state, AnimationSourceState::Ready) << rigResult.status.message;
    ASSERT_NE(rigResult.resource, nullptr);
    ASSERT_EQ(rigResult.resource->GetNumBones(), 1u);
    WorldPtr  world = World::CreateWorld();
    WorldDesc desc;
    desc.subSystems.push_back({Name(animation::ANIMATION_WORLD_SYSTEM), {}, true});
    ASSERT_TRUE(world->Build(desc));
    auto                             *actor     = world->CreateActor();
    auto                             *component = actor->AddComponent<animation::AnimationComponent>();
    animation::AnimationComponentData settings;
    settings.skeleton = products.skeletonId;
    settings.clip     = products.clipId;
    settings.loop     = false;
    component->SetConfig(settings);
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
    world->Tick(.5f);
    const auto pose = poses->Describe(world.Get(), actor->GetUuid());
    ASSERT_EQ(pose.state, aurora::SkeletalPoseState::Ready) << pose.diagnostic;
    ASSERT_EQ(pose.models.size(), 1u);
    EXPECT_NEAR(pose.models.front()[3].x, 2.f, .0001f);
    EXPECT_EQ(pose.skeleton.asset, products.skeletonId);
    EXPECT_EQ(Interface<aurora::IRendererProvider>::Get()->GetApi(), nullptr);
    ASSERT_TRUE(session.manager->UnLoadModules());
    session.manager.reset();
    EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationInstanceControl>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::ISkeletalPoseSource>::Get()->GetApi(), nullptr);
    world->Tick(1.f);
    EXPECT_EQ(clipRequest.Poll().state, AnimationSourceState::Ready);
    EXPECT_EQ(rigRequest.Poll().state, AnimationSourceState::Ready);
    clipRequest = {};
    rigRequest  = {};
    EXPECT_TRUE(clipResult.assetLease);
    EXPECT_TRUE(rigResult.assetLease);
    EXPECT_EQ(rigResult.resource->GetNumBones(), 1u);
    EXPECT_NEAR(clipResult.resource->GetDuration(), 31.f / 30.f, .0001f);
}

TEST(AnimationModules, ConflictingAssetProvidersPreserveOwnersAndAllowRetry)
{
    for (const bool conflictIsClip : {true, false}) {
        SCOPED_TRACE(conflictIsClip ? "clip" : "skeleton");
        AnimationModuleSession session;
        ASSERT_TRUE(session.manager->RegisterModule({"Animation.World", {"Animation.GraphAssets"}}));
        ConflictingClipSource     clip;
        ConflictingSkeletonSource skeleton;
        if (conflictIsClip) {
            ScopedAnimationSource<IAnimationClipSource> publication(clip);
            EXPECT_FALSE(session.Start());
            EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), &clip);
            EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
        } else {
            ScopedAnimationSource<IAnimationSkeletonSource> publication(skeleton);
            EXPECT_FALSE(session.Start());
            EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), &skeleton);
            EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
        }
        EXPECT_FALSE(session.manager->IsModuleInitialized("Animation.World"));
        EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name(animation::ANIMATION_WORLD_SYSTEM)));
        EXPECT_EQ(Interface<IAnimationInstanceControl>::Get()->GetApi(), nullptr);
        EXPECT_EQ(Interface<IAnimationPoseContributionRegistry>::Get()->GetApi(), nullptr);
        EXPECT_EQ(Interface<aurora::ISkeletalPoseSource>::Get()->GetApi(), nullptr);
        const auto typeCount = SerializationContext::Get()->GetAllTypes().size();
        ASSERT_TRUE(session.Start());
        EXPECT_NE(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
        EXPECT_NE(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
        EXPECT_EQ(SerializationContext::Get()->GetAllTypes().size(), typeCount);
        ASSERT_TRUE(session.manager->UnLoadModules());
        EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
        EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
        ASSERT_TRUE(session.Start());
        EXPECT_EQ(SerializationContext::Get()->GetAllTypes().size(), typeCount);
        EXPECT_EQ(Interface<aurora::IRendererProvider>::Get()->GetApi(), nullptr);
    }
}

TEST(AnimationModules, RealProvidersUnregisterAndRequestsOutliveModuleManager)
{
    struct SystemNotify final : ISystemNotify {
        void SetExit() override
        {
        }
        ModuleManager *GetModuleManager() const override
        {
            return manager;
        }
        ModuleManager *manager = nullptr;
    } system;
    auto manager   = std::make_unique<ModuleManager>();
    system.manager = manager.get();
    Interface<ISystemNotify>::Get()->Register(system);
    manager->RegisterModule({"Aurora.Metadata", {"Animation.GraphAssets"}});
    manager->RegisterModule({"Aurora.Render", {"Aurora.Metadata"}});
    manager->RegisterModule({"Animation.World", {"Animation.GraphAssets"}});
#if ANIMATION_TEST_EDITOR
    manager->RegisterModule({"Aurora.Render.Editor", {"Aurora.Metadata", "Aurora.Render"}});
    manager->RegisterModule({"Animation.Editor", {"Animation.GraphAssets", "Animation.World", "Aurora.Render.Editor"}});
#endif
    manager->TopoSort();
    StartArguments arguments;
    arguments.args = {"Animation.ModuleTest", "--aurora-provider-only"};
    ASSERT_TRUE(manager->LoadModules(arguments));
    manager->StartModules();
    auto *clips = Interface<IAnimationClipSource>::Get()->GetApi();
    auto *rigs  = Interface<IAnimationSkeletonSource>::Get()->GetApi();
    ASSERT_NE(clips, nullptr);
    ASSERT_NE(rigs, nullptr);
    ASSERT_NE(Interface<IAnimationInstanceControl>::Get()->GetApi(), nullptr);
    ASSERT_NE(Interface<IAnimationPoseContributionRegistry>::Get()->GetApi(), nullptr);
    ASSERT_NE(Interface<aurora::ISkeletalPoseSource>::Get()->GetApi(), nullptr);
    auto      clipRequest = clips->Request({});
    auto      rigRequest  = rigs->Request({});
    WorldPtr  world       = World::CreateWorld();
    WorldDesc desc;
    desc.subSystems.push_back({Name("Animation"), {}, true});
    world->Build(desc);
    ASSERT_NE(world->GetSubSystem(Name("Animation")), nullptr);
#if ANIMATION_TEST_EDITOR
    using namespace sky::editor;
    auto extensions = std::make_unique<EditorExtensionHost>();
    for (auto &entry : EditorExtensionRegistry::Get()->TakeAll())
        extensions->Add(std::move(entry));
    extensions->RegisterAll();
    ASSERT_TRUE(AssetViewDataRegistry::Get()->Has("AuroraSkin"));
    ASSERT_TRUE(AssetViewDataRegistry::Get()->Has("AnimationClip"));
    extensions->UnregisterAll();
    EXPECT_FALSE(AssetViewDataRegistry::Get()->Has("AuroraSkin"));
    extensions->RegisterAll();
    ASSERT_TRUE(AssetViewDataRegistry::Get()->Has("AuroraSkin"));
    auto skinSummary = AssetViewDataRegistry::Get()->Build("AuroraSkin", Uuid::Create());
    EXPECT_FALSE(skinSummary.IsValid());
    struct PreviewHost final : IAssetPreviewProvider {
        AssetPreviewResult CreateSession(AssetPreviewScene value) override
        {
            input = std::move(value);
            ++created;
            return AssetPreviewHandle{Uuid::Create(), Uuid::Create()};
        }
        AssetPreviewStatusResult Resize(AssetPreviewHandle, uint32_t, uint32_t) override
        {
            return AssetPreviewStatus{AssetPreviewState::Ready};
        }
        AssetPreviewStatusResult Update(AssetPreviewHandle, EditorCamera) override
        {
            return AssetPreviewStatus{AssetPreviewState::Ready};
        }
        AssetPreviewStatusResult Status(AssetPreviewHandle) const override
        {
            return AssetPreviewStatus{AssetPreviewState::Ready};
        }
        AssetPreviewStatusResult CloseSession(AssetPreviewHandle) override
        {
            ++closed;
            return AssetPreviewStatus{AssetPreviewState::Closed};
        }
        AssetPreviewScene input;
        int               created = 0, closed = 0;
    } previewHost;
    AssetPreviewProviderRegistry::Get()->SetProvider(&previewHost);
    auto *viewProvider = AssetViewProviderRegistry::Get()->Find("AnimationClip");
    ASSERT_NE(viewProvider, nullptr);
    auto document = viewProvider->OpenDocument(Uuid::Create(), "AnimationClip");
    ASSERT_NE(document.document, nullptr);
    auto content  = document.document->CreateContent(nullptr);
    auto viewport = document.document->CreatePreview(nullptr);
    ASSERT_NE(content, nullptr);
    ASSERT_NE(viewport, nullptr);
    EditorScopeStack::Get()->Push("assetViewer");
    auto oldPreviewAction = EditorActionRegistry::Get()->GetSnapshot("animation.preview.play");
    EditorScopeStack::Get()->Pop("assetViewer");
    ASSERT_FALSE(oldPreviewAction.action.id.empty());
    content->Arrange({0, 0, 600, 800});
    viewport->Arrange({0, 0, 320, 480});
    ASSERT_EQ(content->GetChildren().size(), 1u);
    auto      *form     = static_cast<ReflectedFormView *>(content->GetChildren().front().get());
    const auto skeleton = Uuid::Create(), mesh = Uuid::Create(), skin = Uuid::Create(), material = Uuid::Create();
    for (const auto &[name, value] :
         {std::pair{"skeleton", skeleton}, std::pair{"mesh", mesh}, std::pair{"skin", skin}, std::pair{"material", material}}) {
        bool edited = false;
        for (auto &section : form->Form().GetSections())
            for (auto &field : section.fields)
                if (field.descriptor.GetName() == name)
                    edited = form->Form().Edit(field, Any(value), document.document->History());
        ASSERT_TRUE(edited) << name;
    }
    document.document->Tick(0);
    ASSERT_EQ(previewHost.created, 1);
    ASSERT_TRUE(previewHost.input.world);
    ASSERT_EQ(previewHost.input.world->GetActors().size(), 1u);
    ASSERT_NE(previewHost.input.world->GetSubSystem(Name("Animation")), nullptr);
    auto       *previewActor  = previewHost.input.world->GetActors().front().get();
    const auto *meshType      = SerializationContext::Get()->FindType("SkeletalMeshComponent");
    const auto *animationType = SerializationContext::Get()->FindType("AnimationComponent");
    ASSERT_NE(meshType, nullptr);
    ASSERT_NE(animationType, nullptr);
    auto *meshComponent = previewActor->GetComponent(meshType->info->registeredId);
    ASSERT_NE(meshComponent, nullptr);
    ASSERT_NE(previewActor->GetComponent(animationType->info->registeredId), nullptr);
    {
        const auto *dataType = meshComponent->GetPersistentDataType();
        ASSERT_NE(dataType, nullptr);
        const auto *dataNode = GetTypeNode(dataType->registeredId);
        ASSERT_NE(dataNode, nullptr);
        const auto configuredSkin = PropertyDescriptor(meshComponent->GetPersistentData(), &dataNode->members.at("skin"), "skin", {}).GetValue();
        ASSERT_NE(configuredSkin.GetAsConst<Uuid>(), nullptr);
        EXPECT_EQ(*configuredSkin.GetAsConst<Uuid>(), skin);
    }
    EXPECT_NE(previewHost.input.world.Get(), world.Get());
    struct ParameterControl final : IAnimationInstanceControl {
        Uuid                    parameter = Uuid::Create();
        AnimationParam          value     = .25f;
        AnimationInstanceStatus Find(const World *world, const Uuid &actor) const override
        {
            AnimationInstanceStatus state;
            state.handle.world = world;
            state.handle.actor = actor;
            state.state        = AnimationSourceState::Ready;
            state.parameters   = {{parameter, "Speed", value}};
            return state;
        }
        AnimationStatus Control(const AnimationInstanceHandle &, AnimationControlOp, float) override
        {
            return {};
        }
        AnimationStatus SetParameter(const AnimationInstanceHandle &, const Uuid &id, const AnimationParam &next) override
        {
            if (id != parameter || next.index() != value.index())
                return {AnimationError::InvalidAsset, "parameter identity mismatch"};
            value = next;
            return {};
        }
    } parameterControl;
    auto *productionControl = Interface<IAnimationInstanceControl>::Get()->GetApi();
    Interface<IAnimationInstanceControl>::Get()->Register(parameterControl);
    document.document->Tick(0);
    document.document->Tick(0);
    PropertyField *parameterValue = nullptr, *parameterList = nullptr;
    const auto     findFields = [&](auto &&visit, std::vector<PropertyField> &fields) -> void {
        for (auto &field : fields) {
            if (field.descriptor.GetName() == "floatValue")
                parameterValue = &field;
            if (field.descriptor.GetName() == "parameters")
                parameterList = &field;
            visit(visit, field.children);
        }
    };
    for (auto &section : form->Form().GetSections())
        findFields(findFields, section.fields);
    ASSERT_NE(parameterValue, nullptr);
    ASSERT_NE(parameterList, nullptr);
    EXPECT_FALSE(form->Form().RemoveSequenceElement(*parameterList, 0, document.document->History()));
    ASSERT_TRUE(form->Form().Edit(*parameterValue, Any(.75f), document.document->History()));
    for (int i = 0; i < 4; ++i)
        document.document->Tick(0);
    EXPECT_FLOAT_EQ(std::get<float>(parameterControl.value), .75f);
    ASSERT_TRUE(document.document->History().Undo());
    document.document->Tick(0);
    EXPECT_FLOAT_EQ(std::get<float>(parameterControl.value), .25f);
    ASSERT_TRUE(document.document->History().Redo());
    document.document->Tick(0);
    EXPECT_FLOAT_EQ(std::get<float>(parameterControl.value), .75f);
    Interface<IAnimationInstanceControl>::Get()->Register(*productionControl);
#endif
    manager->UnLoadModules();
    EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationInstanceControl>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationPoseContributionRegistry>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::ISkeletalPoseSource>::Get()->GetApi(), nullptr);
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name("Animation")));
    manager.reset();
    system.manager = nullptr;
#if ANIMATION_TEST_EDITOR
    EXPECT_EQ(AssetViewProviderRegistry::Get()->Find("AnimationClip"), nullptr);
    EXPECT_EQ(AssetViewProviderRegistry::Get()->Find("AnimationGraph"), nullptr);
    EXPECT_FALSE(AssetViewDataRegistry::Get()->Has("AuroraSkin"));
    EXPECT_FALSE(AssetViewDataRegistry::Get()->Has("AnimationClip"));
    document.document->Tick(0);
    viewport.reset();
    content.reset();
    document.document.reset();
    EXPECT_EQ(previewHost.closed, 1);
    previewHost.input.world.Reset(nullptr);
    AssetPreviewProviderRegistry::Get()->SetProvider(nullptr);
    extensions.reset();
    skinSummary = {};
    EXPECT_FALSE(oldPreviewAction.action.enabled());
    oldPreviewAction = {};
#endif
    world->Tick(1.f);
    EXPECT_EQ(clipRequest.Poll().state, AnimationSourceState::Error);
    EXPECT_EQ(rigRequest.Poll().state, AnimationSourceState::Error);
    AssetExecutor::Get()->WaitForAll();
    world.Reset(nullptr);
    clipRequest = {};
    rigRequest  = {};
    // Reflection remains callable after runtime sessions and owned requests are gone.
    const auto *retainedType = SerializationContext::Get()->FindType("AnimationComponent");
    ASSERT_NE(retainedType, nullptr);
    auto reflectedComponent = MakeAny(retainedType->info->registeredId);
    EXPECT_TRUE(reflectedComponent);
    reflectedComponent = {};
    Interface<ISystemNotify>::Get()->UnRegister();
}

#if ANIMATION_TEST_EDITOR
TEST(AnimationModules, FailedEditorSessionPreservesActiveViewsAndCanRetry)
{
    ModuleManager first;
    ASSERT_TRUE(first.RegisterModule({"Animation.Editor", {"Animation.GraphAssets"}}));
    ASSERT_TRUE(first.TopoSort());
    StartArguments arguments;
    arguments.args = {"Animation.ModuleTest"};
    ASSERT_TRUE(first.LoadModules(arguments));
    sky::editor::EditorExtensionHost firstExtensions;
    for (auto &entry : sky::editor::EditorExtensionRegistry::Get()->TakeAll())
        firstExtensions.Add(std::move(entry));
    firstExtensions.RegisterAll();
    const auto *documents     = sky::editor::AssetViewProviderRegistry::Get();
    const auto *summaries     = sky::editor::AssetViewDataRegistry::Get();
    const auto *firstProvider = documents->Find("AnimationClip");
    ASSERT_NE(firstProvider, nullptr);
    ASSERT_TRUE(summaries->Has("AnimationClip"));
    const auto typeCount = SerializationContext::Get()->GetAllTypes().size();

    ModuleManager second;
    ASSERT_TRUE(second.RegisterModule({"Animation.Editor", {"Animation.GraphAssets"}}));
    ASSERT_TRUE(second.TopoSort());
    EXPECT_FALSE(second.LoadModules(arguments));
    EXPECT_FALSE(second.IsModuleInitialized("Animation.Editor"));
    EXPECT_EQ(documents->Find("AnimationClip"), firstProvider);
    EXPECT_TRUE(summaries->Has("AnimationClip"));
    EXPECT_TRUE(sky::editor::EditorExtensionRegistry::Get()->TakeAll().empty());
    EXPECT_EQ(SerializationContext::Get()->GetAllTypes().size(), typeCount);
    ASSERT_TRUE(second.UnLoadModules());
    EXPECT_EQ(documents->Find("AnimationClip"), firstProvider);
    EXPECT_TRUE(summaries->Has("AnimationClip"));

    firstExtensions.UnregisterAll();
    ASSERT_TRUE(first.UnLoadModules());
    EXPECT_EQ(documents->Find("AnimationClip"), nullptr);
    EXPECT_FALSE(summaries->Has("AnimationClip"));
    ASSERT_TRUE(second.LoadModules(arguments));
    sky::editor::EditorExtensionHost retryExtensions;
    for (auto &entry : sky::editor::EditorExtensionRegistry::Get()->TakeAll())
        retryExtensions.Add(std::move(entry));
    retryExtensions.RegisterAll();
    EXPECT_NE(documents->Find("AnimationClip"), nullptr);
    EXPECT_TRUE(summaries->Has("AnimationClip"));
    EXPECT_EQ(SerializationContext::Get()->GetAllTypes().size(), typeCount);
    retryExtensions.UnregisterAll();
    ASSERT_TRUE(second.UnLoadModules());
    EXPECT_EQ(documents->Find("AnimationClip"), nullptr);
    EXPECT_FALSE(summaries->Has("AnimationClip"));
}
#endif

#if ANIMATION_TEST_COOK
TEST(AnimationModules, MetadataOnlyCookBuildsGraphClipAndSkeletonWithoutRuntimeServices)
{
    AnimationModuleSession session;
    ASSERT_TRUE(session.manager->RegisterModule({"Animation.Builder", {"Animation.GraphAssets"}}));
    ASSERT_TRUE(session.Start());
    EXPECT_FALSE(session.manager->IsModuleInitialized("Animation.World"));
    EXPECT_FALSE(session.manager->IsModuleInitialized("Aurora.Render"));
    EXPECT_FALSE(session.manager->IsModuleInitialized("Aurora.Metadata"));
    EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::IRendererProvider>::Get()->GetApi(), nullptr);
    AnimationModuleProducts products;
    ASSERT_TRUE(products.Init());
    products.UseSourceCatalog();
    const auto writeSource = [&](const std::string &path, const void *data, size_t size) {
        const auto file = products.sources->CreateOrOpenFile(path);
        if (!file) {
            return false;
        }
        const auto output = file->WriteAsArchive();
        if (!output || !output->SaveRaw(static_cast<const char *>(data), size)) {
            return false;
        }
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
        AssetProductInspection inspection;
        ASSERT_TRUE(AssetManager::Get()->InspectProduct(info->uuid, products.bundle, inspection));
        EXPECT_EQ(inspection.type, builder->QueryType(extension));
    };
    const auto skeletonText = "{\"bones\":[{\"name\":\"" + products.joint + "\",\"parent\":-1}]}";
    ASSERT_TRUE(writeSource("rig.skeleton", skeletonText.data(), skeletonText.size()));
    auto      *catalog  = AssetDataBase::Get();
    const auto skeleton = catalog->RegisterAsset("rig.skeleton", false);
    ASSERT_NE(skeleton, nullptr);
    ASSERT_NO_FATAL_FAILURE(cook(skeleton, ".skeleton"));

    AnimationClipAssetData clipSource;
    clipSource.name             = Uuid::Create().ToString();
    clipSource.frameRate        = 30.f;
    clipSource.sourceFrameCount = 31;
    clipSource.skeleton         = skeleton->uuid;
    AnimNodeChannelData channel;
    channel.name           = products.joint;
    channel.position.times = {0, 30};
    channel.position.keys  = {{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}};
    clipSource.nodeChannels.push_back(channel);
    OMemoryArchive      bytes;
    BinaryOutputArchive archive(bytes);
    ASSERT_TRUE(clipSource.SaveSource(archive));
    ASSERT_TRUE(writeSource("motion.clip", bytes.Data(), bytes.Size()));
    const auto clip = catalog->RegisterAsset("motion.clip", false);
    ASSERT_NE(clip, nullptr);
    ASSERT_NO_FATAL_FAILURE(cook(clip, ".clip"));

    ASSERT_TRUE(writeSource("motion.graph", "{}", 2));
    const auto graph = catalog->RegisterAsset("motion.graph", false);
    ASSERT_NE(graph, nullptr);
    animation::GraphSource graphSource;
    graphSource.definition.document = graph->uuid;
    graphSource.definition.skeleton = skeleton->uuid;
    animation::GraphNode clipNode;
    clipNode.id   = Uuid::Create();
    clipNode.clip = clip->uuid;
    animation::GraphNode outputNode;
    outputNode.id                 = Uuid::Create();
    outputNode.kind               = animation::GraphNodeKind::Output;
    graphSource.definition.output = outputNode.id;
    graphSource.definition.nodes  = {clipNode, outputNode};
    graphSource.definition.links  = {{clipNode.id, animation::GraphPin::Pose, outputNode.id, animation::GraphPin::InputA}};
    std::string graphText;
    ASSERT_TRUE(animation::WriteGraphSource(graphSource, graphText));
    ASSERT_TRUE(writeSource("motion.graph", graphText.data(), graphText.size()));
    ASSERT_NO_FATAL_FAILURE(cook(graph, ".graph"));
    EXPECT_FALSE(WorldSubSystemRegistry::Get().IsRegistered(Name(animation::ANIMATION_WORLD_SYSTEM)));
    EXPECT_EQ(Interface<IAnimationClipSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<aurora::IRendererProvider>::Get()->GetApi(), nullptr);
}

TEST(AnimationModules, MetadataOwnersSurviveCookRuntimeAndEditorReload)
{
    struct SystemNotify final : ISystemNotify {
        void SetExit() override
        {
        }
        ModuleManager *GetModuleManager() const override
        {
            return manager;
        }
        ModuleManager *manager = nullptr;
    } system;
    Interface<ISystemNotify>::Get()->Register(system);
    const TypeNode *componentType = nullptr;
    AssetBuilder   *graphBuilder  = nullptr;
    size_t          typeCount     = 0;
    for (int session = 0; session < 2; ++session) {
        ModuleManager manager;
        system.manager = &manager;
        manager.RegisterModule({"Aurora.Metadata", {"Animation.GraphAssets"}});
        manager.RegisterModule({"Aurora.Render", {"Aurora.Metadata"}});
        manager.RegisterModule({"Aurora.Cook", {"Aurora.Metadata"}});
        manager.RegisterModule({"Animation.World", {"Animation.GraphAssets"}});
        manager.RegisterModule({"Animation.Builder", {"Animation.GraphAssets"}});
    #if ANIMATION_TEST_EDITOR
        manager.RegisterModule({"Aurora.Render.Editor", {"Aurora.Metadata", "Aurora.Render"}});
        manager.RegisterModule({"Animation.Editor", {"Animation.GraphAssets", "Animation.World", "Aurora.Render.Editor"}});
    #endif
        manager.TopoSort();
        StartArguments args;
        args.args = {"Animation.ModuleTest", "--aurora-provider-only"};
        ASSERT_TRUE(manager.LoadModules(args));
        auto *context        = SerializationContext::Get();
        auto *currentType    = context->FindType("AnimationComponent");
        auto *currentBuilder = AssetBuilderManager::Get()->QueryBuilder(".graph");
        ASSERT_NE(currentType, nullptr);
        ASSERT_NE(currentBuilder, nullptr);
        if (session == 0) {
            componentType = currentType;
            graphBuilder  = currentBuilder;
            typeCount     = context->GetAllTypes().size();
        } else {
            EXPECT_EQ(currentType, componentType);
            EXPECT_EQ(currentBuilder, graphBuilder);
            EXPECT_EQ(context->GetAllTypes().size(), typeCount);
        }
    #if ANIMATION_TEST_EDITOR
        auto *provider = sky::editor::AssetViewProviderRegistry::Get()->Find("AnimationGraph");
        ASSERT_NE(provider, nullptr);
        for (int window = 0; window < 2; ++window) {
            auto document = provider->OpenDocument(Uuid::Create(), "AnimationGraph");
            ASSERT_NE(document.document, nullptr);
            EXPECT_NE(document.document->CreateContent(nullptr), nullptr);
            EXPECT_NE(document.document->CreatePreview(nullptr), nullptr);
        }
    #endif
        manager.UnLoadModules();
        system.manager = nullptr;
    #if ANIMATION_TEST_EDITOR
        sky::editor::EditorExtensionRegistry::Get()->TakeAll();
    #endif
    }
    EXPECT_TRUE(MakeAny(componentType->info->registeredId));
    EXPECT_EQ(AssetBuilderManager::Get()->QueryBuilder(".graph"), graphBuilder);
    EXPECT_EQ(graphBuilder->QueryType(".graph"), "AnimationGraph");
    Interface<ISystemNotify>::Get()->UnRegister();
}
#endif
