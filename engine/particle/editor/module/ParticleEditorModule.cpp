#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <editor/ui/AssetViewProvider.h>
#include <framework/interface/IModule.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/editor/ParticleEditor.h>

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
            return true;
        }
        void Shutdown() override
        {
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
    };
} // namespace sky::particle::editor
REGISTER_MODULE_TAGGED(sky::particle::editor::ParticleEditorModule)
