#include <core/logger/Logger.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <editor/ui/AssetViewProvider.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/editor/ParticleEditor.h>

#if defined(SKY_PARTICLE_EDITOR_HAS_MCP)
    #include <mcp/McpRegistry.h>
    #include <particle/editor/ParticleMcpProvider.h>
#endif

namespace sky::particle::editor {
    class ParticleEditorModule final : public IModule {
    public:
        void RegisterMeta() override
        {
            RegisterParticleAuthoringTypes(SerializationContext::Get());
            RegisterParticleAssetViews(SerializationContext::Get());
        }
        bool Init(const StartArguments &) override
        {
            if (provider || sky::editor::AssetViewProviderRegistry::Get()->Find("ParticleEffect"))
                return false;
            provider = CreateParticleViewProvider();
            if (!provider)
                return false;
            sky::editor::AssetViewProviderRegistry::Get()->Register("ParticleEffect", provider.get());
            sky::editor::PropertyUiMetaRegistry::Get()
                ->ForType(MakeComponentTypeId("ParticleComponentData"))
                .Member("rateScale", sky::editor::PropertyUiMeta{.rangeMin = 0.0});
            sky::editor::ComponentEditorRegistry::Get()->Register({
                .componentTypeId = MakeComponentTypeId("ParticleComponent"),
                .menuCategory    = "Particle",
            });
            RegisterParticleAssetViews();
#if defined(SKY_PARTICLE_EDITOR_HAS_MCP)
            if (auto *mcpReg = sky::mcp::McpRegistry::Get(); mcpReg != nullptr) {
                mcpProvider = std::make_unique<ParticleMcpProvider>();
                if (!mcpProvider->Register(*mcpReg)) {
                    LOG_W("ParticleEditorModule", "ParticleMcpProvider failed to register one or more MCP entries");
                }
            }
#endif
            return true;
        }
        void Shutdown() override
        {
#if defined(SKY_PARTICLE_EDITOR_HAS_MCP)
            if (mcpProvider != nullptr) {
                if (auto *mcpReg = sky::mcp::McpRegistry::Get(); mcpReg != nullptr) {
                    mcpProvider->Unregister(*mcpReg);
                }
                mcpProvider.reset();
            }
#endif
            if (!provider)
                return;
            UnregisterParticleAssetViews();
            sky::editor::ComponentEditorRegistry::Get()->Unregister(MakeComponentTypeId("ParticleComponent"));
            sky::editor::PropertyUiMetaRegistry::Get()->UnregisterType(MakeComponentTypeId("ParticleComponentData"));
            sky::editor::AssetViewProviderRegistry::Get()->Unregister("ParticleEffect", provider.get());
            provider.reset();
        }

    private:
        std::unique_ptr<sky::editor::IAssetViewProvider> provider;
#if defined(SKY_PARTICLE_EDITOR_HAS_MCP)
        std::unique_ptr<ParticleMcpProvider> mcpProvider;
#endif
    };
} // namespace sky::particle::editor
REGISTER_MODULE_TAGGED(sky::particle::editor::ParticleEditorModule)
