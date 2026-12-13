//
// Created on 2026/11/10.
//
#include "EnvironmentPayload.h"

#include <cstddef>
#include <cstring>
#include <type_traits>

namespace sky::weather {
    static_assert(std::is_trivially_copyable_v<EnvironmentPayload>);
    namespace {
        EnvironmentFrame ToFrame(const EnvironmentPayload &wire)
        {
            EnvironmentFrame frame;
            frame.values           = wire.values;
            frame.celestial        = wire.celestial;
            frame.cloudOffset      = wire.cloudOffset;
            frame.animationSeconds = wire.animationSeconds;
            frame.skyEnabled       = wire.skyEnabled != 0;
            frame.weatherClock     = wire.weatherClock != 0;
            if (wire.hasSource)
                frame.source = wire.source;
            return frame;
        }
    } // namespace

    std::variant<aurora::RendererError, aurora::FrameExtensionPayload>
    EncodeEnvironment(const EnvironmentSettings &settings, aurora::ViewportId output, double timeSeconds)
    {
        auto evaluated = EvaluateEnvironment(settings, nullptr, timeSeconds);
        if (const auto *error = std::get_if<WeatherError>(&evaluated))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, error->message};
        return EncodeEnvironment(std::get<EnvironmentFrame>(evaluated), output);
    }

    std::variant<aurora::RendererError, aurora::FrameExtensionPayload> EncodeEnvironment(const EnvironmentFrame &frame, aurora::ViewportId output)
    {
        if (auto error = ValidateEnvironmentFrame(frame))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, error->message};
        if (!frame.enabled || !output.IsValid())
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_ARGUMENT, "Environment output or enabled state is invalid"};
        EnvironmentPayload wire;
        wire.values           = frame.values;
        wire.celestial        = frame.celestial;
        wire.skyEnabled       = frame.skyEnabled ? 1u : 0u;
        wire.cloudOffset      = frame.cloudOffset;
        wire.animationSeconds = frame.animationSeconds;
        wire.hasSource        = frame.source ? 1u : 0u;
        wire.weatherClock     = frame.weatherClock ? 1u : 0u;
        if (frame.source)
            wire.source = *frame.source;
        aurora::FrameExtensionPayload payload;
        payload.feature = Name("weather.environment");
        payload.outputs = {output};
        payload.bytes.resize(sizeof(wire));
        std::memcpy(payload.bytes.data(), &wire, sizeof(wire));
        return payload;
    }

    std::variant<aurora::RendererError, EnvironmentPayload> DecodeEnvironment(const aurora::FrameExtensionPayload &payload)
    {
        if (payload.feature != Name("weather.environment") || payload.outputs.size() != 1 || !payload.outputs.front().IsValid() ||
            payload.bytes.size() != sizeof(EnvironmentPayload) || !payload.resources.empty())
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, "Invalid environment payload envelope"};
        constexpr auto fogFlagOffset =
            offsetof(EnvironmentPayload, values) + offsetof(EnvironmentValues, physical) + offsetof(PhysicalEnvironmentSettings, volumetricFog);
        const bool disabled = false, enabled = true;
        if (std::memcmp(payload.bytes.data() + fogFlagOffset, &disabled, sizeof(bool)) != 0 &&
            std::memcmp(payload.bytes.data() + fogFlagOffset, &enabled, sizeof(bool)) != 0)
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, "Invalid volumetric fog flag"};
        EnvironmentPayload wire;
        std::memcpy(&wire, payload.bytes.data(), sizeof(wire));
        if (wire.version != EnvironmentPayload::VERSION || wire.skyEnabled > 1 || wire.hasSource > 1 || wire.weatherClock > 1 ||
            (!wire.hasSource &&
             (wire.source.world || wire.source.generation || wire.source.revision || wire.source.tick || wire.source.clockRevision)))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, "Invalid environment payload version, flags or source"};
        if (auto error = ValidateEnvironmentFrame(ToFrame(wire)))
            return aurora::RendererError{aurora::RendererErrorCode::INVALID_PACKET, error->message};
        return wire;
    }

    std::variant<aurora::RendererError, EnvironmentFrame> DecodeEnvironmentFrame(const aurora::FrameExtensionPayload &payload)
    {
        auto decoded = DecodeEnvironment(payload);
        if (const auto *error = std::get_if<aurora::RendererError>(&decoded))
            return *error;
        return ToFrame(std::get<EnvironmentPayload>(decoded));
    }
} // namespace sky::weather
