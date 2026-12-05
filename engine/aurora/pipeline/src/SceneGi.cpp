//
// Created on 2026/11/28.
//

#include <aurora/pipeline/SceneGi.h>

#include <bit>
#include <cmath>

namespace sky::aurora {
    std::optional<RendererError> ValidateSceneGi(const SceneGiSettings &value)
    {
        const auto invalid = [](const char *message) { return RendererError{RendererErrorCode::INVALID_ARGUMENT, message}; };
        if (value.enabled > 1)
            return invalid("GI enabled flag must be zero or one");
        if (value.method >= SceneGiMethod::END || (value.vctResolution != 32 && value.vctResolution != 64) || value.vctForceFullUpdate > 1 ||
            (value.vctConeCount != 4 && value.vctConeCount != 7))
            return invalid("GI method, VCT resolution (32 or 64) cone count (4 or 7) or full-update flag is invalid");
        if (value.countX < 2 || value.countY < 2 || value.countZ < 2 || value.countX > 32 || value.countY > 32 || value.countZ > 32 ||
            uint64_t(value.countX) * value.countY * value.countZ > 4096)
            return invalid("GI requires 2..32 probes per axis and at most 4096 probes");
        if (value.raysPerProbe < 32 || value.raysPerProbe > 256 || !std::has_single_bit(value.raysPerProbe) || !value.probesPerFrame ||
            value.probesPerFrame > 4096)
            return invalid("GI ray count must be a power of two in 32..256; update budget must be in 1..4096");
        const auto range = [](float v, float low, float high) { return std::isfinite(v) && v >= low && v <= high; };
        if (!range(value.spacing, 0.05f, 1000) || !range(value.maxDistance, value.spacing, 10000) ||
            !range(value.normalBias, 0.001f, value.spacing * 0.5f) || !range(value.historyWeight, 0, 0.99f) || !range(value.strength, 0, 8) ||
            value.debug >= SceneGiDebug::END)
            return invalid("GI spacing, distance, bias, history, strength or debug mode is invalid");
        for (const float coordinate : value.origin.v)
            if (!range(coordinate, -100000, 100000))
                return invalid("GI volume origin exceeds its finite coordinate range");
        return {};
    }
} // namespace sky::aurora
