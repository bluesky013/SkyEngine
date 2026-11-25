#pragma once

#include <unordered_map>
#include <weather/EnvironmentFrame.h>

namespace sky::weather {
    struct EnvironmentEvaluation {
        Uuid                            attachment;
        std::optional<EnvironmentFrame> frame;
        WeatherStatus                   error;
        WeatherStatus                   authoredFallback;
        bool                            celestialEnabled = false;
    };

    // Main-thread packet scope freezes successes, failures and missing bindings equally.
    class EnvironmentFrameEvaluator final {
    public:
        WeatherStatus         BeginExtraction(double timeSeconds);
        void                  EndExtraction();
        EnvironmentEvaluation Evaluate(const Uuid &world, double timeSeconds);

    private:
        std::unordered_map<Uuid, EnvironmentEvaluation> worlds;
        double                                          extractionTime = 0;
        bool                                            extracting     = false;
    };
} // namespace sky::weather
