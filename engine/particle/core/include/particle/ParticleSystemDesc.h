#pragma once

#include <core/util/Uuid.h>
#include <particle/ParticleOps.h>

#include <cstdint>
#include <variant>
#include <vector>

namespace sky::particle {

    struct SpriteRendererConfig {
        ParticleSpriteAlignment alignment        = ParticleSpriteAlignment::CAMERA_FACING;
        ParticleBlendMode       blend            = ParticleBlendMode::ALPHA;
        Uuid                    texture;
        Vector2                 pivotOffset{0.f, 0.f};
        float                   velocityStretch  = 0.f;
        float                   stretchMinLength = 0.f;
        float                   stretchMaxLength = 0.f;
    };

    struct RibbonRendererConfig {
        ParticleBlendMode blend        = ParticleBlendMode::ALPHA;
        Uuid              texture;
        float             width        = 0.1f;
        uint32_t          tessellation = 1u;
        bool              faceCamera   = true;
    };

    using ParticleRendererPayload = std::variant<SpriteRendererConfig, RibbonRendererConfig>;

    static_assert(std::variant_size_v<ParticleRendererPayload> == static_cast<size_t>(ParticleRendererType::END));

    constexpr ParticleRendererType GetRendererType(const ParticleRendererPayload &payload) noexcept
    {
        return static_cast<ParticleRendererType>(payload.index());
    }

    struct ParticleRendererNode {
        Name                    name;
        bool                    enabled = true;
        ParticleRendererPayload payload;
    };

    struct ParticleEmitterDesc {
        Name                              name;
        bool                              enabled   = true;
        ParticleSimTarget                 simTarget = ParticleSimTarget::CPU;
        ParticleSimSpace                  simSpace  = ParticleSimSpace::WORLD;
        uint32_t                          capacity  = 256u;
        std::vector<ParticleStageOpNode>  emitterInit;
        std::vector<ParticleStageOpNode>  emitterUpdate;
        std::vector<ParticleStageOpNode>  particleSpawn;
        std::vector<ParticleStageOpNode>  solverUpdate;
        std::vector<ParticleRendererNode> renderers;
    };

    struct ParticleSystemDesc {
        uint32_t                           schemaVersion = 1u;
        ParticleSystemSettings             settings;
        std::vector<ParticleUserParamDesc> userParameters;
        std::vector<ParticleEmitterDesc>   emitters;
    };

    ParticleEmitterDesc MakeParticleEmitterPreset(ParticlePresetKind preset, Name emitterName = {});

} // namespace sky::particle
