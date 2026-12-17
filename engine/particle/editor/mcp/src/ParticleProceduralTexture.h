//
// Deterministic procedural RGBA8 sprite texture generator for Particle MCP.
//

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::particle::editor {

    enum class ParticleTexturePreset : uint8_t {
        SOFT_CIRCLE = 0,
        GLOW,
        SPARK,
        SMOKE_PUFF,
        RING,
        STREAK,
        END,
    };

    struct ParticleTextureDesc {
        ParticleTexturePreset preset           = ParticleTexturePreset::SOFT_CIRCLE;
        uint32_t              size             = 128u;
        float                 softness         = 0.5f;
        float                 exponent         = 2.0f;
        uint32_t              seed             = 1337u;
        uint32_t              subUvCols        = 1u;
        uint32_t              subUvRows        = 1u;
        bool                  premultiplyAlpha = false;
    };

    ParticleTexturePreset ParseParticleTexturePreset(std::string_view token) noexcept;
    std::string_view      ParticleTexturePresetToString(ParticleTexturePreset preset) noexcept;

    bool GenerateParticleTexturePng(const ParticleTextureDesc &desc,
                                    std::vector<uint8_t>      &outPng,
                                    uint32_t                  &outWidth,
                                    uint32_t                  &outHeight,
                                    std::string               &outError);

} // namespace sky::particle::editor
