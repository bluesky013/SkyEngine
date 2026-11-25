//
// Created on 2026/11/11.
//
#include <particle/ParticleInputs.h>

#include <cmath>

namespace sky::particle {
    bool ValidateParticleInput(const ParticleInstanceInput &input, std::string &error)
    {
        const auto  valid = [](float v, float low, float high) { return std::isfinite(v) && v >= low && v <= high; };
        const auto &v     = input.advectionVelocity;
        if (!valid(input.rateScale, 0.f, ParticleInputLimits::MAX_RATE_SCALE) || !valid(input.exposure, 0.f, 1.f) ||
            !valid(v.x, -ParticleInputLimits::MAX_ADVECTION_COMPONENT, ParticleInputLimits::MAX_ADVECTION_COMPONENT) ||
            !valid(v.y, -ParticleInputLimits::MAX_ADVECTION_COMPONENT, ParticleInputLimits::MAX_ADVECTION_COMPONENT) ||
            !valid(v.z, -ParticleInputLimits::MAX_ADVECTION_COMPONENT, ParticleInputLimits::MAX_ADVECTION_COMPONENT) ||
            (input.source && (!input.source->world || !input.source->generation || !input.source->revision))) {
            error = "Particle input rate, exposure, advection or source stamp is invalid";
            return false;
        }
        error.clear();
        return true;
    }
} // namespace sky::particle
