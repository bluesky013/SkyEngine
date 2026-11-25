#include <weather/adaptor/EnvironmentFrameEvaluator.h>

#include <cmath>
#include <framework/interface/Interface.h>
#include <weather/IWeatherSession.h>
#include <weather/adaptor/EnvironmentComponent.h>

namespace sky::weather {
    namespace {
        WeatherResult<std::shared_ptr<const WeatherSnapshot>> AcquireWorldSnapshot(const Uuid &world)
        {
            auto *provider = Interface<IWeatherWorldProvider>::Get()->GetApi();
            if (!provider)
                return WeatherError{WeatherErrorCode::NOT_READY, "Weather World provider is unavailable"};
            auto resolved = provider->Resolve(world);
            if (const auto *error = std::get_if<WeatherError>(&resolved))
                return *error;
            const auto &session  = std::get<std::shared_ptr<IWeatherSession>>(resolved);
            auto        snapshot = session ? session->AcquireSnapshot() : nullptr;
            if (!snapshot)
                return WeatherError{WeatherErrorCode::NOT_READY, "Weather snapshot is unavailable"};
            if (snapshot->stamp.world != world)
                return WeatherError{WeatherErrorCode::INCOMPATIBLE, "Weather snapshot belongs to another World"};
            if (snapshot->stopped)
                return WeatherError{WeatherErrorCode::STOPPED, "Weather snapshot is stopped"};
            return snapshot;
        }

        EnvironmentEvaluation EvaluateWorld(const Uuid &world, double timeSeconds)
        {
            EnvironmentEvaluation result;
            const auto           *authored = EnvironmentRegistry::Get()->Find(world);
            if (!authored)
                return result;
            const auto settings     = *authored;
            result.attachment       = EnvironmentRegistry::Get()->GetAttachment(world);
            result.celestialEnabled = settings.enabled && settings.celestial.enabled;
            if (!settings.enabled)
                return result;
            std::shared_ptr<const WeatherSnapshot> snapshot;
            if (UsesWeather(settings)) {
                auto acquired = AcquireWorldSnapshot(world);
                if (const auto *error = std::get_if<WeatherError>(&acquired)) {
                    if (settings.weather.requireWeather || (error->code != WeatherErrorCode::NOT_READY && error->code != WeatherErrorCode::STOPPED)) {
                        result.error = *error;
                        return result;
                    }
                    result.authoredFallback = *error;
                } else
                    snapshot = std::move(std::get<std::shared_ptr<const WeatherSnapshot>>(acquired));
            }
            auto evaluated = EvaluateEnvironment(settings, snapshot.get(), timeSeconds);
            if (const auto *error = std::get_if<WeatherError>(&evaluated))
                result.error = *error;
            else
                result.frame = std::move(std::get<EnvironmentFrame>(evaluated));
            return result;
        }
    } // namespace

    WeatherStatus EnvironmentFrameEvaluator::BeginExtraction(double timeSeconds)
    {
        if (extracting)
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Environment extraction is already active"};
        if (!std::isfinite(timeSeconds))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Environment extraction time must be finite"};
        extractionTime = timeSeconds;
        extracting     = true;
        return {};
    }

    void EnvironmentFrameEvaluator::EndExtraction()
    {
        worlds.clear();
        extracting = false;
    }

    EnvironmentEvaluation EnvironmentFrameEvaluator::Evaluate(const Uuid &world, double timeSeconds)
    {
        if (!extracting)
            return EvaluateWorld(world, timeSeconds);
        const auto found = worlds.find(world);
        if (found != worlds.end())
            return found->second;
        return worlds.emplace(world, EvaluateWorld(world, extractionTime)).first->second;
    }
} // namespace sky::weather
