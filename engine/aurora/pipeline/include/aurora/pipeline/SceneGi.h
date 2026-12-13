//
// Created on 2026/11/28.
//

#pragma once

#include <aurora/renderer/RendererTypes.h>
#include <optional>

namespace sky::aurora {
    enum class SceneGiDebug : uint32_t { COMPOSITE, INDIRECT_ONLY, END };
    enum class SceneGiMethod : uint32_t { PROBES, VCT, VCT_PROBES, END };
    struct SceneGiSettings {
        void SetEnabled(bool value)
        {
            enabled = value ? 1u : 0u;
        }
        bool IsEnabled() const
        {
            return enabled != 0;
        }
        uint32_t      enabled = 0;
        Vector3       origin{-8, 0, -8};
        float         spacing = 2;
        uint32_t      countX = 8, countY = 4, countZ = 8;
        uint32_t      raysPerProbe = 64, probesPerFrame = 64;
        float         maxDistance = 32, normalBias = 0.15f, historyWeight = 0.9f, strength = 1;
        SceneGiDebug  debug                                     = SceneGiDebug::COMPOSITE;
        SceneGiMethod method                                    = SceneGiMethod::PROBES;
        uint32_t      vctConeCount                              = 4;
        uint32_t      vctResolution                             = 64;
        uint32_t      vctForceFullUpdate                        = 0;
        bool          operator==(const SceneGiSettings &) const = default;
    };
    std::optional<RendererError> ValidateSceneGi(const SceneGiSettings &);
} // namespace sky::aurora
