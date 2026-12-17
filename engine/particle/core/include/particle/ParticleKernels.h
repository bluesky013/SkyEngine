#pragma once

#include <particle/ParticleCompiled.h>

#include <cstdint>
#include <span>
#include <vector>

namespace sky::particle {

    struct CpuParticlePool;
    struct EmitterRuntimeState;

    // Stateless cross-platform PCG32 hash; bit-identical to ParticleCommon.slangh on GPU.
    inline uint32_t PcgHash(uint32_t input) noexcept
    {
        uint32_t state = input * 747796405u + 2891336453u;
        uint32_t word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
        return (word >> 22u) ^ word;
    }

    inline uint32_t PcgCombine(uint32_t a, uint32_t b, uint32_t c = 0u) noexcept
    {
        return PcgHash(PcgHash(a ^ (b * 1664525u + 1013904223u)) ^ (c * 2246822519u + 3266489917u));
    }

    inline float PcgUnitFloat(uint32_t hash) noexcept
    {
        return static_cast<float>(hash & 0x00ffffffu) / static_cast<float>(0x01000000u);
    }

    inline float PcgRange(uint32_t hash, float minVal, float maxVal) noexcept
    {
        return maxVal > minVal ? minVal + (maxVal - minVal) * PcgUnitFloat(hash) : minVal;
    }

    struct EmitterFrameInput {
        float                                   deltaSeconds       = 0.f;
        Matrix4                                 emitterToWorld     = Matrix4::Identity();
        Matrix4                                 worldToEmitter     = Matrix4::Identity();
        float                                   componentRateScale = 1.f;
        float                                   lodRateScale       = 1.f;
        bool                                    allowSpawn         = true;
        bool                                    culled             = false;
        uint32_t                                maxSpawnBudget     = UINT32_MAX;
        std::span<const ParticleUserParamValue> resolvedUserParams;
    };

    struct EmitterStepOutput {
        GpuEmitterFrameHeader header;
        std::vector<Vector4>  dynamicArena;
        bool                  shouldSimulate = false;
        bool                  resetRequested = false;
        uint32_t              warmupSubsteps = 0u;
        float                 warmupSubDt    = 0.f;
    };

    // Pure stateless stage kernels: operate only on immutable CompiledEmitterProgram + mutable state.
    struct ParticleKernels {
        static void ExecuteEmitterInit(const CompiledEmitterProgram &program,
                                       uint32_t                      instanceSeed,
                                       EmitterRuntimeState          &state);

        static void ExecuteEmitterUpdate(const CompiledEmitterProgram &program,
                                         const EmitterFrameInput      &input,
                                         uint32_t                      currentAliveCount,
                                         EmitterRuntimeState          &state,
                                         EmitterStepOutput            &output);

        static void ExecuteParticleSpawn(const CompiledEmitterProgram  &program,
                                         const GpuEmitterFrameHeader   &header,
                                         std::span<const Vector4>       dynamicArena,
                                         CpuParticlePool               &pool,
                                         std::vector<GpuParticleEvent> *eventsOut = nullptr);

        static void ExecuteParticleSpawnFromEvents(const CompiledEmitterProgram     &program,
                                                   const GpuEmitterFrameHeader      &header,
                                                   std::span<const Vector4>          dynamicArena,
                                                   const GpuSubEmitterSpawnHeader   &rule,
                                                   std::span<const GpuParticleEvent> events,
                                                   CpuParticlePool                  &pool,
                                                   std::vector<GpuParticleEvent>    *eventsOut = nullptr,
                                                   uint32_t                          maxSpawn  = UINT32_MAX);

        static void ExecuteSolverUpdate(const CompiledEmitterProgram  &program,
                                        const GpuEmitterFrameHeader   &header,
                                        std::span<const Vector4>       dynamicArena,
                                        CpuParticlePool               &pool,
                                        std::vector<GpuParticleEvent> *eventsOut = nullptr);

        // Executes warmup steps directly on CPU pool (for CPU emitters during initialization).
        static void ExecuteCpuWarmup(const CompiledEmitterProgram &program,
                                     const EmitterFrameInput      &baseInput,
                                     EmitterRuntimeState          &state,
                                     CpuParticlePool              &pool);
    };

} // namespace sky::particle
