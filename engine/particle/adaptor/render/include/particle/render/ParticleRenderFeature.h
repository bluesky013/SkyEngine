#pragma once

#include <aurora/adaptor/renderer/ISceneRenderExtensionSource.h>
#include <aurora/renderer/IRenderFeature.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleRenderTypes.h>
#include <particle/ParticleView.h>
#include <particle/render/IParticleRendererBackend.h>

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>

namespace sky::particle {

    class GpuParticleSimulator;

    class ParticleRenderFeature final : public aurora::ISceneRenderExtension {
    public:
        explicit ParticleRenderFeature(aurora::ShaderResources resources = {});
        ~ParticleRenderFeature() override;

        Name GetName() const override
        {
            return Name("particle");
        }
        uint32_t GetOrder() const override
        {
            return 100u;
        }
        bool SupportsReverseDepth() const override
        {
            return true;
        }
        aurora::SceneTemporalResponse GetTemporalResponse() const override
        {
            return aurora::SceneTemporalResponse::REACTIVE;
        }
        bool RequiresDepth() const override
        {
            return true;
        }
        bool RequiresSampledDepth() const override
        {
            return true;
        }
        std::optional<aurora::RendererError> Validate(const aurora::FrameExtensionPayload &) const override;
        aurora::FrameOperationResult         Prepare(aurora::FrameFeaturePrepareContext &) override;
        aurora::FrameOperationResult
             Build(aurora::FrameGraphBuildContext &, const aurora::SceneRenderStageContext &, const aurora::FrameExtensionPayload &) override;
        void OnRetired() override;

    private:
        aurora::ShaderResources                                                                   files;
        std::unique_ptr<GpuParticleSimulator>                                                     gpuSimulator;
        std::array<std::unique_ptr<IParticleRendererBackend>, static_cast<size_t>(ParticleRendererType::END)> backends;
    };

    // World input, GPU capability publication, and resource publication belong to the host's main-thread packet producer.
    class ParticleRenderSource final : public aurora::ISceneRenderExtensionSource,
                                       public IParticleRenderSink,
                                       public IParticleViewProvider,
                                       public IParticleGpuCapabilityProvider {
    public:
        explicit ParticleRenderSource(aurora::RenderFeatureId id) : id(id) {}

        void                                 Submit(std::shared_ptr<const ParticleRenderFrame>) override;
        void                                 RequestRetire();
        void                                 RemoveWorld(const Uuid &) override;
        bool                                 GetView(const Uuid &, ParticleViewInfo &) const override;
        std::vector<ParticleViewInfo>        GetViews(const Uuid &) const override;
        ParticleGpuCapabilities              GetCapabilities() const noexcept override;
        std::optional<aurora::RendererError> Append(aurora::FramePacket &, const aurora::SceneExtensionSourceContext &) override;

    private:
        struct ViewBinding {
            aurora::ViewportId output;
            ParticleViewInfo   info;
        };
        struct PendingGpuAccum {
            uint32_t                       spawnCount     = 0u;
            float                          accumulatedDt  = 0.f;
            bool                           resetRequested = false;
            bool                           simulate       = false;
            std::vector<GpuSubEmitterLink> incomingSubEmitters;
        };
        struct CachedParticleMesh {
            uint64_t             revision = 0u;
            std::vector<Vector4> vertices;
        };
        std::optional<aurora::RendererError> BuildAdditions(const aurora::SceneExtensionSourceContext &,
                                                            std::span<const aurora::RenderResourceKey>,
                                                            aurora::FramePacket &,
                                                            std::unordered_map<Uuid, std::vector<ViewBinding>> &,
                                                            std::vector<aurora::RenderResourceKey> &,
                                                            std::unordered_map<Uuid, std::vector<Uuid>> &,
                                                            std::vector<Uuid> &);
        void                                 MergeAdditions(aurora::FramePacket &, aurora::FramePacket &&);

        std::shared_ptr<ParticleRenderFeature>                               feature;
        aurora::ShaderResources                                              shaders;
        aurora::RenderFeatureId                                              id;
        aurora::RenderFeatureId                                              registeredScene;
        uint64_t                                                             registeredEpoch       = 0u;
        uint64_t                                                             registeredDeviceEpoch = 0u;
        std::unordered_map<Uuid, std::shared_ptr<const ParticleRenderFrame>> frames;
        std::unordered_map<Uuid, std::unordered_map<Uuid, PendingGpuAccum>>  pendingGpuByWorld;
        std::unordered_map<Uuid, uint64_t>                                   consumedGpuRevisionByWorld;
        std::unordered_map<Uuid, std::vector<ViewBinding>>                   views;
        std::vector<aurora::RenderResourceKey>                               published;
        Uuid                                                                 whiteId = Uuid::Create();
        std::shared_ptr<const aurora::RenderResourcePayload>                 whitePayload;
        uint64_t                                                             whiteDeviceEpoch = 0u;
        std::unordered_map<Uuid, CachedParticleMesh>                         meshCache;
        std::atomic<bool>                                                    gpuCapsReady{false};
    };

} // namespace sky::particle
