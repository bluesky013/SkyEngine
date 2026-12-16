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

        struct ResolvedWorldInput {
            EnvironmentEvaluation                  evaluation;
            std::optional<EnvironmentSettings>     settings;
            std::shared_ptr<const WeatherSnapshot> snapshot;
        };

        ResolvedWorldInput EvaluateWorld(const Uuid &world, double timeSeconds)
        {
            ResolvedWorldInput out;
            auto              &result   = out.evaluation;
            const auto        *authored = EnvironmentRegistry::Get()->Find(world);
            if (!authored)
                return out;
            out.settings            = *authored;
            const auto &settings    = *out.settings;
            result.attachment       = EnvironmentRegistry::Get()->GetAttachment(world);
            result.celestialEnabled = settings.enabled && settings.celestial.enabled;
            if (!settings.enabled)
                return out;
            if (UsesWeather(settings)) {
                auto acquired = AcquireWorldSnapshot(world);
                if (const auto *error = std::get_if<WeatherError>(&acquired)) {
                    if (settings.weather.requireWeather || (error->code != WeatherErrorCode::NOT_READY && error->code != WeatherErrorCode::STOPPED)) {
                        result.error = *error;
                        return out;
                    }
                    result.authoredFallback = *error;
                } else
                    out.snapshot = std::move(std::get<std::shared_ptr<const WeatherSnapshot>>(acquired));
            }
            auto evaluated = EvaluateEnvironment(settings, out.snapshot.get(), timeSeconds);
            if (const auto *error = std::get_if<WeatherError>(&evaluated))
                result.error = *error;
            else
                result.frame = std::move(std::get<EnvironmentFrame>(evaluated));
            return out;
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

    const EnvironmentFrameEvaluator::CachedWorld &EnvironmentFrameEvaluator::ResolveWorld(const Uuid &world, double timeSeconds)
    {
        const auto found = worlds.find(world);
        if (found != worlds.end())
            return found->second;
        auto        resolved = EvaluateWorld(world, timeSeconds);
        CachedWorld cached{std::move(resolved.evaluation), std::move(resolved.settings), std::move(resolved.snapshot)};
        return worlds.emplace(world, std::move(cached)).first->second;
    }

    EnvironmentEvaluation EnvironmentFrameEvaluator::Evaluate(const Uuid &world, double timeSeconds)
    {
        if (!extracting)
            return EvaluateWorld(world, timeSeconds).evaluation;
        return ResolveWorld(world, extractionTime).evaluation;
    }

    EnvironmentEvaluation EnvironmentFrameEvaluator::EvaluateAt(const Uuid &world, double timeSeconds, const Vector3 &samplePosition)
    {
        auto evaluateFrom = [&](const CachedWorld &cached, double effectiveTime) -> EnvironmentEvaluation {
            if (!cached.settings || !cached.evaluation.frame || !cached.snapshot || cached.snapshot->volumes.empty())
                return cached.evaluation;
            EnvironmentEvaluation localized = cached.evaluation;
            localized.localized             = true;
            auto evaluated                  = EvaluateEnvironmentAt(*cached.settings, cached.snapshot.get(), effectiveTime, samplePosition);
            if (const auto *error = std::get_if<WeatherError>(&evaluated)) {
                localized.frame.reset();
                localized.error = *error;
            } else {
                localized.frame = std::move(std::get<EnvironmentFrame>(evaluated));
            }
            return localized;
        };

        if (!extracting) {
            auto        resolved = EvaluateWorld(world, timeSeconds);
            CachedWorld temp{std::move(resolved.evaluation), std::move(resolved.settings), std::move(resolved.snapshot)};
            return evaluateFrom(temp, timeSeconds);
        }
        return evaluateFrom(ResolveWorld(world, extractionTime), extractionTime);
    }
} // namespace sky::weather
