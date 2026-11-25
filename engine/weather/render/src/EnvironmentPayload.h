//
// Created on 2026/11/10.
//
#pragma once

#include <weather/render/EnvironmentRenderFeature.h>

namespace sky::weather {
    struct EnvironmentPayload {
        static constexpr uint32_t VERSION    = 5;
        uint32_t                  version    = VERSION;
        uint32_t                  skyEnabled = 1;
        EnvironmentValues         values;
        CelestialFrame            celestial;
        Vector2                   cloudOffset{};
        double                    animationSeconds = 0.0;
        WeatherStamp              source;
        uint32_t                  hasSource    = 0;
        uint32_t                  weatherClock = 0;
    };
    std::variant<aurora::RendererError, EnvironmentPayload> DecodeEnvironment(const aurora::FrameExtensionPayload &);
} // namespace sky::weather
