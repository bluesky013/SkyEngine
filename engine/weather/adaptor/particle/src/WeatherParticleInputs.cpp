//
// Created on 2026/11/11.
//
#include <weather/particle/WeatherParticleInputs.h>

#include <cmath>
#include <framework/interface/Interface.h>
#include <weather/IWeatherSession.h>
#include <weather/particle/PrecipitationComponent.h>

namespace sky::weather {
    bool WeatherParticleInputs::Evaluate(const Uuid                                     &world,
                                         std::span<const particle::ParticleInputRequest> requests,
                                         std::vector<particle::ParticleInstanceInput>   &output,
                                         std::string                                    &error)
    {
        if (!world) {
            error = "Precipitation requires a valid World";
            return false;
        }
        if (requests.empty()) {
            output.clear();
            error.clear();
            return true;
        }
        std::vector<PrecipitationSettings> settings;
        for (const auto &request : requests) {
            if (!request.actor || !request.attachment || !std::isfinite(request.position.x) || !std::isfinite(request.position.y) ||
                !std::isfinite(request.position.z)) {
                error = "Invalid precipitation request";
                return false;
            }
            const auto *binding = PrecipitationRegistry::Get()->Find(world, request.actor);
            if (!binding) {
                error = "Particle actor has no Weather precipitation binding";
                return false;
            }
            settings.push_back(*binding);
        }
        auto *provider = Interface<IWeatherWorldProvider>::Get()->GetApi();
        if (!provider) {
            error = "Weather provider is unavailable for precipitation";
            return false;
        }
        const auto resolved = provider->Resolve(world);
        if (const auto *failure = std::get_if<WeatherError>(&resolved)) {
            error = failure->message;
            return false;
        }
        const auto &session  = std::get<std::shared_ptr<IWeatherSession>>(resolved);
        const auto  snapshot = session ? session->AcquireSnapshot() : nullptr;
        if (!snapshot || snapshot->stamp.world != world) {
            error = "Precipitation snapshot is unavailable or belongs to another World";
            return false;
        }
        std::vector<particle::ParticleInstanceInput> values;
        values.reserve(settings.size());
        for (size_t i = 0; i < settings.size(); ++i) {
            const auto evaluated = EvaluatePrecipitationAt(settings[i], *snapshot, requests[i].position);
            if (const auto *failure = std::get_if<WeatherError>(&evaluated)) {
                error = failure->message;
                return false;
            }
            const auto                     &frame = std::get<PrecipitationFrame>(evaluated);
            particle::ParticleInstanceInput input;
            input.rateScale         = frame.rateScale;
            input.exposure          = frame.exposure;
            input.advectionVelocity = frame.advectionVelocity;
            input.paused            = frame.paused;
            input.source            = {frame.source.world, frame.source.generation, frame.source.revision, frame.source.clockRevision};
            if (!particle::ValidateParticleInput(input, error))
                return false;
            values.push_back(std::move(input));
        }
        output = std::move(values);
        error.clear();
        return true;
    }
} // namespace sky::weather
