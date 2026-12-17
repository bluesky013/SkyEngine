#pragma once

#include <core/environment/Singleton.h>
#include <core/name/Name.h>
#include <core/util/Uuid.h>
#include <particle/ParticleCompiled.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace sky::particle {

    enum class ParticleGpuPass : uint8_t { INIT_FREE_LIST, SPAWN, PREPARE_SIM_ARGS, SIMULATE, BUILD_DRAW_ARGS, RENDER, END };

    struct ParticleGpuCapabilities {
        bool compute          = false;
        bool indirectDraw     = false;
        bool indirectDispatch = false;
        bool storageBuffers   = false;

        bool SupportsGpuParticles() const noexcept
        {
            return compute && indirectDraw && indirectDispatch && storageBuffers;
        }
    };

    // Registered by Particle.Render; queried by Particle.World to make GPU fallback explicit.
    class IParticleGpuCapabilityProvider {
    public:
        virtual ~IParticleGpuCapabilityProvider()                         = default;
        virtual ParticleGpuCapabilities GetCapabilities() const noexcept = 0;
    };

    // Sub-emitter link consumed on GPU (parent GPU emitter -> child GPU emitter, or CPU events -> child GPU emitter).
    struct GpuSubEmitterLink {
        Uuid                     sourceInstanceId; // Valid for GPU->GPU; null for CPU->GPU inline events
        GpuSubEmitterSpawnHeader rule;
        std::vector<GpuParticleEvent> cpuEvents;   // Populated when parent ran on CPU
    };

    // Renderer-agnostic GPU simulation command; renderers attach via compiled `renderers[]`.
    struct GpuParticleSimFrame {
        Uuid                                          instanceId;
        Uuid                                          view;
        uint64_t                                      worldRevision = 0u;
        uint64_t                                      programHash   = 0u;
        std::shared_ptr<const CompiledEmitterProgram> program;
        GpuEmitterFrameHeader                         frameHeader;
        std::vector<Vector4>                          dynamicArena;
        bool                                          resetRequested    = false;
        bool                                          simulateThisFrame = true;
        uint32_t                                      warmupSubsteps    = 0u;
        float                                         warmupSubDt       = 0.f;
        std::vector<CompiledRenderer>                 renderers;
        std::vector<GpuSubEmitterLink>                incomingSubEmitters;
    };

    // Reflected runtime telemetry per emitter (pure aggregate for reflection & MCP reporting).
    struct ParticleRuntimeEmitterTelemetry {
        Name                          name;
        ParticleEmitterLifecycleState lifecycleState       = ParticleEmitterLifecycleState::INACTIVE;
        ParticleSimTarget             requestedSimTarget   = ParticleSimTarget::CPU;
        ParticleSimTarget             actualSimTarget      = ParticleSimTarget::CPU;
        uint32_t                      aliveCount           = 0u;
        uint32_t                      capacity             = 0u;
        uint32_t                      effectiveSpawnBudget = 0u;
        bool                          budgetStarved        = false;
        float                         emitterAge           = 0.f;
        uint32_t                      loopIndex            = 0u;
        bool                          enabled              = true;
        bool                          culled               = false;
        float                         lodRateScale         = 1.f;
        float                         cpuSimMs             = 0.f;
        std::string                   fallbackReason;
    };

    struct ParticleRuntimeInstanceTelemetry {
        Uuid                                         actorUuid;
        std::string                                  actorName;
        Uuid                                         effectUuid;
        Uuid                                         viewUuid;
        bool                                         visible = true;
        bool                                         culled  = false;
        std::vector<ParticleRuntimeEmitterTelemetry> emitters;
    };

    // Cross-DLL runtime telemetry bridge: Particle.World registers per-world callbacks, MCP/Editor queries without linking Adaptor.
    class ParticleRuntimeTelemetryRegistry : public Singleton<ParticleRuntimeTelemetryRegistry> {
        friend class Singleton<ParticleRuntimeTelemetryRegistry>;

    public:
        using CollectorFn = std::function<std::vector<ParticleRuntimeInstanceTelemetry>()>;

        void RegisterWorld(const Uuid &worldId, CollectorFn collector)
        {
            std::scoped_lock lock(mutex);
            collectors[worldId] = std::move(collector);
        }

        void UnregisterWorld(const Uuid &worldId)
        {
            std::scoped_lock lock(mutex);
            collectors.erase(worldId);
        }

        std::vector<ParticleRuntimeInstanceTelemetry> CollectForWorld(const Uuid &worldId) const
        {
            CollectorFn fn;
            {
                std::scoped_lock lock(mutex);
                const auto       it = collectors.find(worldId);
                if (it != collectors.end())
                    fn = it->second;
            }
            return fn ? fn() : std::vector<ParticleRuntimeInstanceTelemetry>{};
        }

    private:
        ParticleRuntimeTelemetryRegistry() = default;

        mutable std::mutex                      mutex;
        std::unordered_map<Uuid, CollectorFn>   collectors;
    };

} // namespace sky::particle
