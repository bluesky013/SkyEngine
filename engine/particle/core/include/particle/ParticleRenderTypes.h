#pragma once

#include <core/math/Matrix4.h>
#include <core/util/Uuid.h>
#include <particle/ParticleGpuContract.h>
#include <particle/ParticleInputs.h>
#include <particle/ParticleState.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace sky::particle {

    // Pure simulation output for a CPU-simulated emitter (zero sprite/mesh/ribbon math).
    struct CpuParticleSimFrame {
        Uuid                              instanceId;
        uint64_t                          programHash = 0u;
        Uuid                              view;
        std::optional<ParticleInputStamp> inputSource;
        Matrix4                           emitterToWorld = Matrix4::Identity();
        ParticleSimSpace                  simSpace       = ParticleSimSpace::WORLD;
        uint32_t                          subUvColumns   = 1u;
        uint32_t                          subUvRows      = 1u;
        std::vector<ParticleState>        states;    // Dense alive particles (96B each).
        std::vector<CompiledRenderer>     renderers; // Renderer backends consume states via unified SSBO.
    };

    struct ParticleRenderFrame {
        Uuid                             world;
        uint64_t                         revision = 0u;
        std::vector<CpuParticleSimFrame> cpuFrames;
        std::vector<GpuParticleSimFrame> gpuFrames;
    };

    class IParticleRenderSink {
    public:
        virtual ~IParticleRenderSink()                                  = default;
        virtual void Submit(std::shared_ptr<const ParticleRenderFrame>) = 0;
        virtual void RemoveWorld(const Uuid &)                          = 0;
    };

} // namespace sky::particle
