#pragma once

#include "SceneAssetFixtures.h"
#include <animation/IAnimationSkeletonSource.h>
#include <animation/assets/SkeletonAssetReflection.h>
#include <array>

#include <aurora/adaptor/assets/AuroraAssetReflection.h>
#include <aurora/adaptor/assets/MaterialAsset.h>
#include <aurora/adaptor/assets/MaterialInstanceAsset.h>
#include <aurora/adaptor/components/AuroraComponentData.h>
#include <aurora/adaptor/renderer/RendererHost.h>
#include <aurora/adaptor/renderer/SceneAssetSource.h>
#include <aurora/pipeline/SceneHighlight.h>
#include <aurora/pipeline/SceneRenderFeature.h>
#include <aurora/rdg/DeviceFrameContext.h>
#include <aurora/rdg/FrameBindings.h>
#include <aurora/rdg/FrozenFrameGraph.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/renderer/IRenderer.h>
#include <aurora/renderer/RendererProvider.h>
#include <aurora/rhi/Device.h>
#include <aurora/rhi/Instance.h>
#include <aurora/rhi/SwapChain.h>
#include <aurora/shader/IShaderCompiler.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <aurora/shader/ShaderResolver.h>
#include <aurora/shader/ShaderTechnique.h>
#include <chrono>
#include <cmath>
#include <core/hash/Hash.h>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <framework/application/ModuleManager.h>
#include <framework/asset/AssetBuilderManager.h>
#include <framework/asset/AssetManager.h>
#include <framework/asset/AssetProductBundle.h>
#include <framework/interface/ISystem.h>
#include <framework/interface/Interface.h>
#include <framework/platform/PlatformBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/window/NativeWindow.h>
#include <framework/world/ComponentFactory.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <thread>

#if defined(_WIN32)
    #include <windows.h>
#endif

#if defined(AURORA_COOK_MODULE_FIXTURE)
    #include <physics/softbody/IMeshAuthoringCompiler.h>
#endif

using namespace sky;
using namespace sky::aurora;

#if defined(AURORA_RENDERER_STATIC_FIXTURE)
extern "C" IModule *sky_module_create_Aurora_Render_Contract();
#elif defined(AURORA_RENDERER_PACKAGED_STATIC)
extern "C" IModule *sky_module_create_Aurora_Render();
extern "C" IModule *sky_module_create_Aurora_Metadata();
extern "C" IModule *sky_module_create_Animation_GraphAssets();
#endif

namespace {
    using ProviderService = Interface<IRendererProvider>;

#if defined(AURORA_RENDERER_STATIC_FIXTURE)
    class MetadataFixture final : public IModule {
        void RegisterMeta() override
        {
            animation::RegisterSkeletonAssetTypes(SerializationContext::Get());
            RegisterAuroraAssetTypes(SerializationContext::Get());
        }
    };
#endif
    void RegisterMetadata(ModuleManager &manager)
    {
#if defined(AURORA_RENDERER_STATIC_FIXTURE)
        manager.AddStaticModule("Aurora.Metadata", [] { return std::make_unique<MetadataFixture>(); });
#elif defined(AURORA_RENDERER_PACKAGED_STATIC)
        manager.AddStaticModule("Animation.GraphAssets", [] { return std::unique_ptr<IModule>(sky_module_create_Animation_GraphAssets()); });
        manager.AddStaticModule("Aurora.Metadata", [] { return std::unique_ptr<IModule>(sky_module_create_Aurora_Metadata()); });
        manager.RegisterModule({"Aurora.Metadata", {"Animation.GraphAssets"}});
#else
        manager.RegisterModule({"Aurora.Metadata", {"Animation.GraphAssets"}});
#endif
        manager.RegisterModule({"Aurora.Render", {"Aurora.Metadata"}});
    }

    struct LoadedProvider {
        ModuleManager manager;
        bool          succeeded = false;
        explicit LoadedProvider(bool providerOnly)
        {
            RegisterMetadata(manager);
#if defined(AURORA_RENDERER_STATIC_FIXTURE)
            manager.AddStaticModule("Aurora.Render", [] { return std::unique_ptr<IModule>(sky_module_create_Aurora_Render_Contract()); });
#elif defined(AURORA_RENDERER_PACKAGED_STATIC)
            manager.AddStaticModule("Aurora.Render", [] { return std::unique_ptr<IModule>(sky_module_create_Aurora_Render()); });
#else
            manager.RegisterModule({"Aurora.Render", {}});
#endif
            manager.TopoSort();
            StartArguments args;
            if (providerOnly)
                args.args = {"RendererModuleTest", "--aurora-provider-only"};
            succeeded = manager.LoadModules(args);
        }
        ~LoadedProvider()
        {
            manager.UnLoadModules();
        }
    };

    struct ScopedProviderRegistration {
        IRendererProvider *provider;
        ~ScopedProviderRegistration()
        {
            if (ProviderService::Get()->GetApi() == provider)
                ProviderService::Get()->UnRegister();
        }
    };
} // namespace
