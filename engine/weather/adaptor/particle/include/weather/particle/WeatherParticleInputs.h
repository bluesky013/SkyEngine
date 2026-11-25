//
// Created on 2026/11/11.
//
#pragma once

#include <particle/ParticleInputs.h>

namespace sky::weather {
    class WeatherParticleInputs final : public particle::IParticleInputProvider {
    public:
        bool Evaluate(const Uuid &world,
                      std::span<const particle::ParticleInputRequest>,
                      std::vector<particle::ParticleInstanceInput> &output,
                      std::string                                  &error) override;
    };
} // namespace sky::weather
