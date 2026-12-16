#include "RendererModuleTestSupport.h"

TEST(RendererModule, DoesNotPublishAnimationSources)
{
    auto *skeletons = Interface<IAnimationSkeletonSource>::Get();
    ASSERT_EQ(skeletons->GetApi(), nullptr);
    ASSERT_EQ(Interface<ISystemNotify>::Get()->GetApi(), nullptr);
    {
        LoadedProvider loaded(true);
        ASSERT_TRUE(loaded.succeeded);
        ASSERT_NE(ProviderService::Get()->GetApi(), nullptr);
        EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
        EXPECT_EQ(skeletons->GetApi(), nullptr);
        loaded.manager.UnLoadModules();
        EXPECT_EQ(skeletons->GetApi(), nullptr);
        EXPECT_EQ(ProviderService::Get()->GetApi(), nullptr);
    }
}

TEST(RendererModule, RendererRegistrationFailurePreservesExternalProvider)
{
    ASSERT_EQ(ProviderService::Get()->GetApi(), nullptr);
    ASSERT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    auto provider = CreateRendererProvider();
    ASSERT_TRUE(provider);
    ProviderService::Get()->Register(*provider);
    ScopedProviderRegistration registration{provider.get()};
    {
        LoadedProvider loaded(true);
        EXPECT_FALSE(loaded.succeeded);
        EXPECT_EQ(ProviderService::Get()->GetApi(), provider.get());
        EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
        loaded.manager.UnLoadModules();
        EXPECT_EQ(ProviderService::Get()->GetApi(), provider.get());
        EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    }
}

TEST(RendererModule, ExternalSkeletonSourceSurvivesRendererSessionsAndFailure)
{
    struct ExternalSkeletonSource final : IAnimationSkeletonSource {
        AnimationSourceRequest<Skeleton> Request(const Uuid &) override
        {
            return {};
        }
        ~ExternalSkeletonSource() override
        {
            auto *service = Interface<IAnimationSkeletonSource>::Get();
            if (service->GetApi() == this)
                service->UnRegister();
        }
    } skeleton;
    auto *skeletons = Interface<IAnimationSkeletonSource>::Get();
    ASSERT_EQ(skeletons->GetApi(), nullptr);
    skeletons->Register(skeleton);
    {
        LoadedProvider loaded(true);
        ASSERT_TRUE(loaded.succeeded);
        EXPECT_EQ(skeletons->GetApi(), &skeleton);
    }
    EXPECT_EQ(skeletons->GetApi(), &skeleton);
    auto provider = CreateRendererProvider();
    ASSERT_TRUE(provider);
    ProviderService::Get()->Register(*provider);
    ScopedProviderRegistration registration{provider.get()};
    {
        LoadedProvider loaded(true);
        EXPECT_FALSE(loaded.succeeded);
        EXPECT_EQ(skeletons->GetApi(), &skeleton);
        EXPECT_EQ(ProviderService::Get()->GetApi(), provider.get());
    }
    EXPECT_EQ(skeletons->GetApi(), &skeleton);
}

TEST(RendererModule, RegistersProviderOnlyInHostEnvironmentAndReloads)
{
    // Obtain the service in the host BEFORE dlopen: catches per-DLL singletons.
    auto *service = ProviderService::Get();
    ASSERT_EQ(service->GetApi(), nullptr);
    for (int iteration = 0; iteration < 2; ++iteration) {
        {
            LoadedProvider loaded(true);
            ASSERT_TRUE(loaded.succeeded);
            EXPECT_NE(service->GetApi(), nullptr);
            EXPECT_EQ(Interface<IRenderer>::Get()->GetApi(), nullptr);
        }
        EXPECT_EQ(service->GetApi(), nullptr);
    }
}

TEST(RendererModule, PersistentAndRuntimeDefinitionsSurviveFailedInitRetryAndManagerReplacement)
{
    auto           *context     = SerializationContext::Get();
    auto           *components  = ComponentFactory::Get();
    const auto      componentId = Uuid::CreateWithSeed(Fnv1a32("StaticMeshComponent"));
    const TypeNode *dataType    = nullptr;
    const TypeNode *runtimeType = nullptr;
    for (uint32_t iteration = 0; iteration < 2; ++iteration) {
        auto external = CreateRendererProvider();
        ASSERT_TRUE(external);
        ProviderService::Get()->Register(*external);
        ScopedProviderRegistration registration{external.get()};
        LoadedProvider             loaded(true);
        ASSERT_FALSE(loaded.succeeded);
        ASSERT_TRUE(loaded.manager.IsModuleInitialized("Aurora.Metadata"));
        ASSERT_FALSE(loaded.manager.IsModuleInitialized("Aurora.Render"));
        const auto *currentData    = context->FindType("StaticMeshComponentData");
        const auto *currentRuntime = context->FindType("StaticMeshComponent");
        ASSERT_NE(currentData, nullptr);
        ASSERT_NE(currentRuntime, nullptr);
        EXPECT_EQ(currentData->info, TypeInfoObj<StaticMeshComponentData>::Get()->RtInfo());
        EXPECT_EQ(components->GetPersistentDataType(componentId), currentData->info);
        const auto *creator = components->Find(componentId);
        ASSERT_NE(creator, nullptr);
        EXPECT_EQ(creator->queryDataType(), currentData->info);
        EXPECT_EQ(currentRuntime->info->registeredId, componentId);
        if (iteration) {
            EXPECT_EQ(currentData, dataType);
            EXPECT_EQ(currentRuntime, runtimeType);
        }
        dataType    = currentData;
        runtimeType = currentRuntime;
        ProviderService::Get()->UnRegister();
        StartArguments args;
        args.args = {"RendererModuleTest", "--aurora-provider-only"};
        ASSERT_TRUE(loaded.manager.LoadModules(args));
        EXPECT_EQ(context->FindType("StaticMeshComponentData"), dataType);
        EXPECT_EQ(context->FindType("StaticMeshComponent"), runtimeType);
        EXPECT_NE(ProviderService::Get()->GetApi(), nullptr);
        loaded.manager.UnLoadModules();
        EXPECT_EQ(ProviderService::Get()->GetApi(), nullptr);
        EXPECT_EQ(context->FindType("StaticMeshComponentData"), dataType);
        EXPECT_EQ(context->FindType("StaticMeshComponent"), runtimeType);
    }
}

#if defined(AURORA_COOK_MODULE_FIXTURE)
TEST(RendererModule, CookSessionRecreationKeepsDefinitionOwnedMaterialPresets)
{
    struct ConfigDirectory {
        std::filesystem::path path;
        bool                  loaded = false;
        ~ConfigDirectory()
        {
            if (loaded)
                AssetBuilderManager::Get()->LoadBuildConfigs({});
            std::error_code error;
            if (!path.empty())
                std::filesystem::remove_all(path, error);
            EXPECT_FALSE(error) << error.message();
        }
    } directory;
    std::error_code error;
    directory.path = std::filesystem::temp_directory_path(error) / ("sky-cook-definition-" + Uuid::Create().ToString());
    ASSERT_FALSE(error);
    FileSystemPtr config   = new NativeFileSystem(FilePath(directory.path));
    const auto    material = Uuid::Create();
    const auto    json     = "{\"defaultBundle\":\"common\",\"bundles\":{\"common\":{\"defaultMaterial\":\"" + material.ToString() + "\"}}}";
    ASSERT_TRUE(config->WriteFileExclusive("mesh_build_presets.json", {reinterpret_cast<const uint8_t *>(json.data()), json.size()}));
    auto *registry = phy::MeshAuthoringCompilerRegistry::Get();
    EXPECT_FALSE(registry->Acquire());
    for (uint32_t iteration = 0; iteration < 2; ++iteration) {
        ModuleManager manager;
        ASSERT_TRUE(manager.RegisterModule({"Aurora.Cook", {"Aurora.Metadata"}}));
        ASSERT_TRUE(manager.TopoSort());
        ASSERT_TRUE(manager.LoadModules({}));
        EXPECT_FALSE(manager.IsModuleInitialized("Aurora.Render"));
        if (!iteration) {
            AssetBuilderManager::Get()->LoadBuildConfigs(config);
            directory.loaded = true;
        }
        auto compiler = registry->Acquire();
        ASSERT_TRUE(compiler);
        std::vector<Uuid> slots;
        const auto        status = compiler->ResolveMaterials("common", 2, {}, slots);
        ASSERT_TRUE(status) << status.message;
        EXPECT_EQ(slots, (std::vector<Uuid>{material, material}));
        manager.UnLoadModules();
        EXPECT_FALSE(registry->Acquire());
        slots.clear();
        EXPECT_TRUE(compiler->ResolveMaterials("common", 1, {}, slots));
        EXPECT_EQ(slots, (std::vector<Uuid>{material}));
    }
}
#endif

TEST(RendererModule, RejectsZeroCountsAndBudgets)
{
    LoadedProvider loaded(true);
    ASSERT_TRUE(loaded.succeeded);
    auto          *provider = ProviderService::Get()->GetApi();
    ASSERT_NE(provider, nullptr);
    for (auto member : {&RendererInitInfo::inflightFrames, &RendererInitInfo::maxPendingPackets, &RendererInitInfo::prepareWorkers,
                        &RendererInitInfo::encodeWorkers, &RendererInitInfo::resourceDescriptors, &RendererInitInfo::samplerDescriptors,
                        &RendererInitInfo::descriptorSets}) {
        RendererInitInfo info;
        info.*member = 0;
        auto result  = provider->Create(info);
        ASSERT_TRUE(std::holds_alternative<RendererError>(result));
        EXPECT_EQ(std::get<RendererError>(result).code, RendererErrorCode::INVALID_ARGUMENT);
    }
    for (auto member : {&RendererInitInfo::maxPendingResourceBytes, &RendererInitInfo::maxUploadBytesPerFrame}) {
        RendererInitInfo info;
        info.*member = 0;
        auto result  = provider->Create(info);
        ASSERT_TRUE(std::holds_alternative<RendererError>(result));
        EXPECT_EQ(std::get<RendererError>(result).code, RendererErrorCode::INVALID_ARGUMENT);
    }
}

TEST(RendererModule, RejectsDescriptorCapacityAboveSupportedRangeBeforeDeviceCreation)
{
    const auto provider = CreateRendererProvider();
    for (auto member : {&RendererInitInfo::resourceDescriptors, &RendererInitInfo::samplerDescriptors, &RendererInitInfo::descriptorSets}) {
        for (const auto value : {RendererInitInfo::MAX_DESCRIPTOR_COUNT + 1, UINT32_MAX}) {
            RendererInitInfo info;
            info.*member      = value;
            const auto result = provider->Create(info);
            ASSERT_TRUE(std::holds_alternative<RendererError>(result));
            EXPECT_EQ(std::get<RendererError>(result).code, RendererErrorCode::INVALID_ARGUMENT);
        }
    }
}

TEST(RendererModule, ModuleCodeStaysResidentWhileSessionsStopAndRestart)
{
#if defined(_WIN32) && !defined(AURORA_RENDERER_STATIC_FIXTURE) && !defined(AURORA_RENDERER_PACKAGED_STATIC)
    HMODULE resident = nullptr;
#endif
    for (uint32_t iteration = 0; iteration < 2; ++iteration) {
        {
            LoadedProvider loaded(true);
            ASSERT_TRUE(loaded.succeeded);
            EXPECT_TRUE(loaded.manager.IsModuleInitialized("Aurora.Render"));
            EXPECT_FALSE(loaded.manager.IsModuleInitialized("missing"));
            ASSERT_NE(ProviderService::Get()->GetApi(), nullptr);
            loaded.manager.UnLoadModules();
            EXPECT_FALSE(loaded.manager.IsModuleInitialized("Aurora.Render"));
            EXPECT_EQ(ProviderService::Get()->GetApi(), nullptr);
            EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
        }
#if defined(_WIN32) && !defined(AURORA_RENDERER_STATIC_FIXTURE) && !defined(AURORA_RENDERER_PACKAGED_STATIC)
        const auto current = GetModuleHandleA("Aurora.Render.dll");
        ASSERT_NE(current, nullptr);
        if (resident)
            EXPECT_EQ(current, resident);
        resident = current;
#endif
    }
}

#if defined(AURORA_RENDERER_STATIC_FIXTURE)
TEST(RendererModule, DuplicateRegistrationDoesNotReplaceOrUnregisterOwner)
{
    ModuleManager manager;
    RegisterMetadata(manager);
    IModule *owner = nullptr;
    manager.AddStaticModule("Aurora.Render", [&] {
        auto module = std::unique_ptr<IModule>(sky_module_create_Aurora_Render_Contract());
        owner       = module.get();
        return module;
    });
    manager.TopoSort();
    auto           duplicate = std::unique_ptr<IModule>(sky_module_create_Aurora_Render_Contract());
    StartArguments args;
    args.args = {"RendererModuleTest", "--aurora-provider-only"};
    ASSERT_TRUE(manager.LoadModules(args));
    auto *provider = ProviderService::Get()->GetApi();
    ASSERT_NE(provider, nullptr);
    auto *skeletons = Interface<IAnimationSkeletonSource>::Get()->GetApi();
    ASSERT_EQ(skeletons, nullptr);
    EXPECT_TRUE(owner->Init(args));
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), skeletons);
    EXPECT_FALSE(duplicate->Init(args));
    duplicate->Shutdown();
    EXPECT_EQ(ProviderService::Get()->GetApi(), provider);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), skeletons);
    owner->Shutdown();
    EXPECT_EQ(ProviderService::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    owner->Shutdown();
    EXPECT_EQ(ProviderService::Get()->GetApi(), nullptr);
    EXPECT_EQ(Interface<IAnimationSkeletonSource>::Get()->GetApi(), nullptr);
    manager.UnLoadModules();
}
#endif

#if defined(_WIN32) && !defined(AURORA_RENDERER_PACKAGED_STATIC) && !defined(AURORA_RENDERER_STATIC_FIXTURE)
TEST(RendererModule, ShaderFutureOwnsCompilerAfterServiceStopsAndCodeRemainsResident)
{
    wchar_t executable[MAX_PATH];
    ASSERT_NE(GetModuleFileNameW(nullptr, executable, MAX_PATH), 0u);
    if (!std::filesystem::is_regular_file(std::filesystem::path(executable).parent_path() / "Aurora.ShaderCompiler.dll"))
        GTEST_SKIP() << "Build Aurora.ShaderCompiler to verify its dynamic module lifetime";
    ShaderCompileFuture            future;
    std::weak_ptr<IShaderCompiler> compiler;
    {
        ModuleManager modules;
        modules.RegisterModule({"Aurora.ShaderCompiler", {}});
        modules.TopoSort();
        ASSERT_TRUE(modules.LoadModules({}));
        compiler = ShaderCompilerFactory::Get().Acquire()->compiler;
        ShaderFileSystem sources;
        sources.AddVirtualFile("lifetime.slang", "float4 VSMain(uint id : SV_VertexID) : SV_Position { return float4(0, 0, 0, 1); }");
        sources.AddVirtualFile("lifetime.slang.json", "{}");
        ShaderResolver          resolver(nullptr, nullptr, sources, 0, 0);
        ShaderResolver::Request request;
        request.relativePath = "lifetime.slang";
        request.entry        = "VSMain";
        request.stage        = ShaderStageFlagBit::VS;
        request.target       = static_cast<uint32_t>(ShaderTarget::SPIRV);
        ShaderCompileResult immediate;
        std::string         error;
        ASSERT_EQ(resolver.ResolveShaderAsync(request, immediate, future, &error), ShaderResolveStatus::Compile) << error;
        modules.UnLoadModules();
    }
    EXPECT_EQ(ShaderCompilerFactory::Get().GetCompiler(), nullptr);
    EXPECT_FALSE(compiler.expired());
    future.RunInline();
    ASSERT_TRUE(future.Succeeded()) << future.Result().errorInfo;
    future = {};
    EXPECT_TRUE(compiler.expired());
    EXPECT_NE(GetModuleHandleA("Aurora.ShaderCompiler.dll"), nullptr);
}
#endif

