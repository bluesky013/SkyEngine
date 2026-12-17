#include <aurora/adaptor/renderer/SceneRenderExtensionSourceRegistry.h>
#include <framework/interface/IModule.h>
#include <framework/interface/Interface.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleView.h>
#include <particle/render/ParticleRenderFeature.h>

#include <memory>

namespace sky::particle {
    class ParticleRenderModule final : public IModule {
    public:
        bool Init(const StartArguments &) override
        {
            if (source || Interface<IParticleRenderSink>::Get()->GetApi() || Interface<IParticleViewProvider>::Get()->GetApi() ||
                Interface<IParticleGpuCapabilityProvider>::Get()->GetApi())
                return false;
            auto candidate =
                std::make_unique<ParticleRenderSource>(aurora::RenderFeatureId{aurora::BuiltinRenderFeatureIndex::PARTICLE, ++extensionGeneration});
            if (!aurora::SceneRenderExtensionSourceRegistry::Get()->Register(*candidate))
                return false;
            source = std::move(candidate);
            Interface<IParticleRenderSink>::Get()->Register(*source);
            Interface<IParticleViewProvider>::Get()->Register(*source);
            Interface<IParticleGpuCapabilityProvider>::Get()->Register(*source);
            return true;
        }
        void Shutdown() override
        {
            if (!source)
                return;
            source->RequestRetire();
            aurora::SceneRenderExtensionSourceRegistry::Get()->UnRegister(*source);
            if (Interface<IParticleGpuCapabilityProvider>::Get()->GetApi() == source.get())
                Interface<IParticleGpuCapabilityProvider>::Get()->UnRegister();
            if (Interface<IParticleViewProvider>::Get()->GetApi() == source.get())
                Interface<IParticleViewProvider>::Get()->UnRegister();
            if (Interface<IParticleRenderSink>::Get()->GetApi() == source.get())
                Interface<IParticleRenderSink>::Get()->UnRegister();
            source.reset();
        }

    private:
        std::unique_ptr<ParticleRenderSource> source;
        uint32_t                              extensionGeneration = 0u;
    };
} // namespace sky::particle
REGISTER_MODULE_TAGGED(sky::particle::ParticleRenderModule)
