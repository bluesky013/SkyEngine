#pragma once

#include <core/hash/Fnv1a.h>
#include <core/util/Uuid.h>
#include <particle/ParticleGpuLayout.h>
#include <particle/ParticleTypes.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky::particle {

    struct ParticleLutAtlas {
        uint32_t             width    = PARTICLE_LUT_WIDTH;
        uint32_t             rowCount = 0u;
        std::vector<Vector4> texels; // Size = width * rowCount, row-major.

        Vector4 Sample(uint32_t row, float t) const noexcept;
        float   SampleChannel(uint32_t row, uint32_t channel, float t) const noexcept;
    };

    enum class DynamicBindingKind : uint8_t { FLOAT_SCALAR, VEC3_XYZ, COLOR_RGBA, CURVE_SCALAR, END };

    struct DynamicParamBinding {
        uint32_t           userParamIndex     = INVALID_PARTICLE_SLOT;
        uint32_t           dynamicFloat4Index = 0u;
        uint32_t           channel            = 0u; // 0..3 for FLOAT_SCALAR / CURVE_SCALAR
        DynamicBindingKind kind               = DynamicBindingKind::FLOAT_SCALAR;
        float              scale              = 1.f;
        Vector3            bias{0.f, 0.f, 0.f};
        uint32_t           lutRow             = INVALID_PARTICLE_SLOT;
        uint32_t           lutChannel         = 0u;
    };

    struct CompiledSubEmitterRule {
        uint32_t             targetEmitterIndex = INVALID_PARTICLE_SLOT;
        ParticleEventTrigger trigger            = ParticleEventTrigger::ON_DEATH;
        uint32_t             spawnCount         = 8u;
        float                probability        = 1.f;
        float                inheritVelocity    = 0.35f;
        bool                 inheritColor       = true;
        float                inheritSizeScale   = 0.5f;
    };

    struct CompiledBurstEntry {
        float    time        = 0.f;
        uint32_t countMin    = 0u;
        uint32_t countMax    = 0u;
        uint32_t cycles      = 1u;
        float    interval    = 0.f;
        float    probability = 1.f;
    };

    // CPU-side compiled emitter control data for Stage 1 (EmitterInit) & Stage 2 (EmitterUpdate).
    struct CompiledEmitterControl {
        float                     duration       = 2.f;
        float                     startDelay     = 0.f;
        ParticleLoopMode          loopMode       = ParticleLoopMode::INFINITE;
        uint32_t                  loopCount      = 1u;
        ParticleCompletionMode    completionMode = ParticleCompletionMode::COMPLETE_WHEN_EMPTY;
        float                     warmupSeconds  = 0.f;
        ParticleSeedMode          seedMode       = ParticleSeedMode::AUTO;
        uint32_t                  fixedSeed      = 1u;
        ParticleBounds            localBounds;

        float                     spawnRateConstant       = 0.f;
        uint32_t                  spawnRateLutRow         = INVALID_PARTICLE_SLOT;
        uint32_t                  spawnRateLutChannel     = 0u;
        uint32_t                  spawnRateUserParamIndex = INVALID_PARTICLE_SLOT;
        float                     spawnRateScale          = 1.f;
        float                     spawnRateBias           = 0.f;

        float                     rateScaleConstant       = 1.f;
        uint32_t                  rateScaleUserParamIndex = INVALID_PARTICLE_SLOT;
        float                     rateScaleScale          = 1.f;
        float                     rateScaleBias           = 0.f;

        float                     spawnPerUnitRate           = 0.f;
        float                     spawnPerUnitMinSpeed       = 0.01f;
        uint32_t                  spawnPerUnitUserParamIndex = INVALID_PARTICLE_SLOT;
        float                     spawnPerUnitScale          = 1.f;
        float                     spawnPerUnitBias           = 0.f;

        std::vector<CompiledBurstEntry> bursts;
    };

    // Renderer-agnostic compiled attachment; concrete renderer backends decode paramBlock by type.
    struct CompiledRenderer {
        Name                 name;
        ParticleRendererType type       = ParticleRendererType::SPRITE;
        ParticleBlendMode    blend      = ParticleBlendMode::ALPHA;
        Uuid                 texture;
        Uuid                 mesh;
        uint32_t             variantKey = 0u;
        std::vector<Vector4> paramBlock; // Variable-length 16B GPU render parameters.
    };

    inline uint32_t ComputeRendererVariantKey(const CompiledRenderer &r) noexcept
    {
        uint32_t key = FNVOffsetBias32;
        key          = Fnv1a32Step(key, static_cast<uint32_t>(r.type));
        key          = Fnv1a32Step(key, static_cast<uint32_t>(r.blend));
        key          = Fnv1a32Step(key, r.texture ? 1u : 0u);
        key          = Fnv1a32Step(key, r.mesh ? 1u : 0u);
        return key;
    }

    struct CompiledEmitterProgram {
        uint64_t                            hash      = 0u;
        Name                                name;
        bool                                enabled   = true;
        ParticleSimTarget                   simTarget = ParticleSimTarget::CPU;
        ParticleSimSpace                    simSpace  = ParticleSimSpace::WORLD;
        uint32_t                            capacity  = 0u;
        CompiledEmitterControl              control;
        uint32_t                            spawnOpOffset    = 0u;
        uint32_t                            spawnOpCount     = 0u;
        uint32_t                            solverOpOffset   = 0u;
        uint32_t                            solverOpCount    = 0u;
        uint32_t                            subUvColumns     = 1u;
        uint32_t                            subUvRows        = 1u;
        uint32_t                            eventTriggerMask = 0u;
        std::vector<GpuStageOp>             opStream;
        std::vector<Vector4>                paramArena;
        uint32_t                            dynamicFloat4Count = 0u;
        std::vector<DynamicParamBinding>    dynamicBindings;
        ParticleLutAtlas                    lutAtlas;
        std::vector<CompiledRenderer>       renderers;
        std::vector<CompiledSubEmitterRule> subEmitters;
        uint64_t                            estimatedGpuBytes = 0u;
    };

    struct CompiledParticleSystem {
        uint32_t                            schemaVersion = 1u;
        uint64_t                            hash          = 0u;
        ParticleSystemSettings              settings;
        std::vector<ParticleUserParamDesc>  userParameters;
        std::vector<CompiledEmitterProgram> emitters;
    };

    uint64_t HashCompiledEmitter(const CompiledEmitterProgram &program) noexcept;
    uint64_t HashCompiledSystem(const CompiledParticleSystem &system) noexcept;
    bool     ValidateCompiledEmitter(const CompiledEmitterProgram &program, std::string &error);
    bool     ValidateCompiledSystem(const CompiledParticleSystem &system, std::string &error);

} // namespace sky::particle
