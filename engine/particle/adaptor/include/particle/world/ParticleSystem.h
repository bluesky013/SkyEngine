#pragma once

#include <framework/asset/Asset.h>
#include <framework/world/World.h>
#include <particle/ParticleCompiled.h>
#include <particle/ParticleEvents.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleInputs.h>
#include <particle/ParticleKernels.h>
#include <particle/ParticlePool.h>
#include <particle/ParticleRenderTypes.h>
#include <particle/ParticleView.h>
#include <particle/world/ParticleComponent.h>
#include <particle/world/ParticleWorldConfig.h>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sky::particle {

    class ParticleEffectAsset;
    struct ParticleViewInfo;

    class ParticleSystem final : public IWorldSubSystem {
    public:
        static constexpr std::string_view NAME = "Particle";

        void OnAttachToWorld(World &world) override;
        void OnDetachFromWorld(World &world) override;
        void OnWorldReset(World &world) override;
        void StartSimulation() override;
        void StopSimulation() override;
        void Tick(float time) override;

        uint32_t                                        GetActiveParticleCount() const;
        bool                                            SetConfig(const ParticleWorldConfig &value);
        const std::string                              &GetLastError() const;
        std::vector<ParticleRuntimeInstanceTelemetry>   CollectRuntimeTelemetry() const;

    private:
        struct InstanceKey {
            Uuid actor;
            Uuid view;
            bool operator==(const InstanceKey &) const = default;
        };
        struct InstanceHash {
            size_t operator()(const InstanceKey &key) const
            {
                return std::hash<Uuid>{}(key.actor) ^ (std::hash<Uuid>{}(key.view) << 1);
            }
        };
        struct EmitterSlot {
            std::shared_ptr<const CompiledEmitterProgram> program;
            Uuid                                          runtimeInstanceId;
            ParticleSimTarget                             actualSimTarget = ParticleSimTarget::CPU;
            std::string                                   fallbackReason;
            EmitterRuntimeState                           state;
            CpuParticlePool                               pool;
            EmitterStepOutput                             lastStep;
            Vector3                                       advectionVelocity{0.f, 0.f, 0.f};
            bool                                          activeByEnableSolo = true;
            float                                         lastCpuSimMs       = 0.f;
        };
        struct Instance {
            Uuid                                        actorUuid;
            std::string                                 actorName;
            Uuid                                        attachment;
            Uuid                                        view;
            ParticleComponentData                       config;
            ParticleInstanceInput                       input;
            std::shared_ptr<Asset<ParticleEffectAsset>> asset;
            uint64_t                                    systemHash = 0u;
            std::vector<ParticleUserParamDesc>          userParamDefs;
            std::vector<ParticleUserParamValue>         resolvedUserParams;
            std::vector<EmitterSlot>                    emitters;
            Uuid                                        productInstance;
            uint64_t                                    previewRevision = 0u;
            Matrix4                                     transform       = Matrix4::Identity();
            std::string                                 error;
            bool                                        pending       = false;
            bool                                        seen          = false;
            bool                                        culled        = false;
            bool                                        previewActive = false;
            float                                       rateScale     = 1.f;
        };

        void                                 Reconcile(World &world, std::span<const ParticleViewInfo> views);
        bool                                 ResolveInputs();
        void                                 RequestInstance(Instance &instance);
        void                                 PollInstance(Instance &instance);
        bool                                 ApplySystem(Instance &instance, const CompiledParticleSystem &compiled);
        void                                 ResolveUserParams(Instance &instance) const;
        void                                 UpdateEnableSoloFlags(Instance &instance) const;
        void                                 Simulate(std::span<const ParticleViewInfo> views, float time);
        void                                 SubmitEvents();
        std::shared_ptr<ParticleRenderFrame> BuildFrame(const World &world, uint64_t frameRevision) const;
        void                                 Publish(World &world);

        World                                                  *world = nullptr;
        ParticleWorldConfig                                     config;
        bool                                                    running      = false;
        bool                                                    sinkAttached = false;
        Uuid                                                    publishedWorld;
        uint64_t                                                revision    = 0u;
        uint64_t                                                assetSerial = 0u;
        std::string                                             lastError;
        std::vector<InstanceKey>                                activeInstances;
        std::vector<ParticleEvent>                              eventScratch;
        std::unordered_map<InstanceKey, Instance, InstanceHash> instances;
    };

} // namespace sky::particle
