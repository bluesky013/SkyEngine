//
// Created on 2026/12/03.
//

#pragma once

#include <cstdint>
#include <string>

namespace sky {
    class SerializationContext;
}

namespace sky::particle {
    struct ParticleWorldConfig {
        uint32_t maxParticles    = 65536;
        uint32_t maxGpuParticles = 1048576;
        bool     simulate        = true;
        float    lodStart        = 30.f;
        float    lodEnd          = 120.f;
        float    lodMinRate      = 0.1f;
        float    cullDistance    = 250.f;
    };

    bool ValidateParticleWorldConfig(const ParticleWorldConfig &, std::string &error);

    bool RegisterParticleWorldConfig(SerializationContext *);
} // namespace sky::particle
