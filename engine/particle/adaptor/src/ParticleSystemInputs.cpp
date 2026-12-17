#include <particle/world/ParticleSystem.h>

#include <framework/interface/Interface.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace sky::particle {
    bool ParticleSystem::ResolveInputs()
    {
        std::vector<ParticleInputRequest> requests;
        for (const auto &id : activeInstances) {
            const auto &instance = instances.at(id);
            if (instance.config.externalInputs)
                requests.push_back({id.actor, instance.attachment, {instance.transform.v[12], instance.transform.v[13], instance.transform.v[14]}});
        }
        if (requests.empty())
            return true;

        std::vector<ParticleInstanceInput> values;
        std::string                        inputError;
        auto                              *provider = Interface<IParticleInputProvider>::Get()->GetApi();
        if (!provider) {
            lastError = "Particle external input provider is unavailable";
            return false;
        }
        if (!provider->Evaluate(world->GetRuntimeId(), requests, values, inputError)) {
            lastError = inputError.empty() ? "Particle input evaluation failed" : inputError;
            return false;
        }
        if (values.size() != requests.size()) {
            lastError = "Particle input batch size does not match requests";
            return false;
        }

        struct Candidate {
            Instance             *instance;
            ParticleInstanceInput input;
            std::vector<Vector3>  velocities;
            bool                  reset = false;
        };
        std::vector<Candidate> candidates;
        size_t                 index = 0u;

        for (const auto &id : activeInstances) {
            auto &instance = instances.at(id);
            if (!instance.config.externalInputs)
                continue;
            Candidate   candidate{&instance, values[index++], {}};
            const auto &input = candidate.input;
            if (!ValidateParticleInput(input, inputError)) {
                lastError = inputError;
                return false;
            }
            if (input.source && input.source->world != world->GetRuntimeId()) {
                lastError = "Particle input source belongs to another World";
                return false;
            }
            const auto &old = instance.input.source;
            candidate.reset = old.has_value() != input.source.has_value();
            if (old && input.source) {
                candidate.reset = old->world != input.source->world || old->generation != input.source->generation ||
                                  old->clockRevision != input.source->clockRevision;
                if (old->world == input.source->world && old->generation == input.source->generation && input.source->revision < old->revision) {
                    lastError = "Particle input revision regressed";
                    return false;
                }
            }
            const double rate = double(instance.config.rateScale) * input.rateScale * input.exposure;
            if (!std::isfinite(rate) || rate > std::numeric_limits<float>::max()) {
                lastError = "Particle combined spawn multiplier overflowed";
                return false;
            }
            auto localVelocity = input.advectionVelocity;
            if ((localVelocity.x != 0.f || localVelocity.y != 0.f || localVelocity.z != 0.f) &&
                std::any_of(instance.emitters.begin(), instance.emitters.end(),
                            [](const auto &emitter) { return emitter.program && emitter.program->simSpace == ParticleSimSpace::LOCAL; })) {
                const auto inverse = instance.transform.Inverse();
                if (!std::all_of(std::begin(inverse.v), std::end(inverse.v), [](float v) { return std::isfinite(v); })) {
                    lastError = "Particle advection requires an invertible local transform";
                    return false;
                }
                const auto velocity = inverse * Vector4{localVelocity.x, localVelocity.y, localVelocity.z, 0.f};
                localVelocity       = {velocity.x, velocity.y, velocity.z};
            }
            if (!std::isfinite(localVelocity.x) || !std::isfinite(localVelocity.y) || !std::isfinite(localVelocity.z)) {
                lastError = "Particle local advection overflowed";
                return false;
            }
            for (const auto &emitter : instance.emitters) {
                const bool isLocal = emitter.program && emitter.program->simSpace == ParticleSimSpace::LOCAL;
                candidate.velocities.push_back(isLocal ? localVelocity : input.advectionVelocity);
            }
            candidates.push_back(std::move(candidate));
        }

        for (auto &candidate : candidates) {
            auto &instance = *candidate.instance;
            instance.input = std::move(candidate.input);
            for (size_t i = 0; i < instance.emitters.size(); ++i) {
                auto &em = instance.emitters[i];
                if (candidate.reset && em.program) {
                    ParticleKernels::ExecuteEmitterInit(*em.program, em.state.rngState, em.state);
                    if (em.actualSimTarget == ParticleSimTarget::CPU) {
                        em.pool.Reset();
                        em.state.resetRequested = false;
                    }
                }
                em.advectionVelocity = candidate.velocities[i];
            }
        }
        return true;
    }
} // namespace sky::particle
