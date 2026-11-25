//
// Created on 2026/11/11.
//
#pragma once

#include <core/math/Vector3.h>
#include <core/util/Uuid.h>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sky::particle {
    struct ParticleInputLimits {
        static constexpr float MAX_RATE_SCALE          = 10000.f;
        static constexpr float MAX_ADVECTION_COMPONENT = 10000.f;
    };

    struct ParticleInputStamp {
        Uuid     world;
        uint64_t generation    = 0;
        uint64_t revision      = 0;
        uint64_t clockRevision = 0;
    };
    struct ParticleInputRequest {
        Uuid    actor;
        Uuid    attachment;
        Vector3 position{};
    };
    struct ParticleInstanceInput {
        float                             rateScale = 1.f;
        float                             exposure  = 1.f;
        Vector3                           advectionVelocity{};
        bool                              paused = false;
        std::optional<ParticleInputStamp> source;
    };
    bool ValidateParticleInput(const ParticleInstanceInput &, std::string &error);

    // Host-thread ordered batch; failure preserves output. Advection is world-space m/s.
    class IParticleInputProvider {
    public:
        virtual ~IParticleInputProvider() = default;
        virtual bool
        Evaluate(const Uuid &world, std::span<const ParticleInputRequest>, std::vector<ParticleInstanceInput> &output, std::string &error) = 0;
    };
} // namespace sky::particle
