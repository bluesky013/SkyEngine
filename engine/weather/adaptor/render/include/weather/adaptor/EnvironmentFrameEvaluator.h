#pragma once

#include <memory>
#include <unordered_map>
#include <weather/EnvironmentFrame.h>

namespace sky::weather {
    struct EnvironmentEvaluation {
        Uuid                            attachment;
        std::optional<EnvironmentFrame> frame;
        WeatherStatus                   error;
        WeatherStatus                   authoredFallback;
        bool                            celestialEnabled = false;
        bool                            localized        = false;
    };

    // Main-thread packet scope freezes successes, failures and missing bindings equally.
    class EnvironmentFrameEvaluator final {
    public:
        WeatherStatus         BeginExtraction(double timeSeconds);
        void                  EndExtraction();
        bool                  IsExtracting() const noexcept
        {
            return extracting;
        }
        EnvironmentEvaluation Evaluate(const Uuid &world, double timeSeconds);
        EnvironmentEvaluation EvaluateAt(const Uuid &world, double timeSeconds, const Vector3 &samplePosition);

    private:
        struct CachedWorld {
            EnvironmentEvaluation                  evaluation;
            std::optional<EnvironmentSettings>     settings;
            std::shared_ptr<const WeatherSnapshot> snapshot;
        };
        const CachedWorld                    &ResolveWorld(const Uuid &world, double timeSeconds);
        std::unordered_map<Uuid, CachedWorld> worlds;
        double                                extractionTime = 0;
        bool                                  extracting     = false;
    };
} // namespace sky::weather
