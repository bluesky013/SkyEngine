//
// Reflected platform-level root budget profile (domain-agnostic).
// Individual subsystems own their own domain configs and register child pools under physical roots.
//

#pragma once

#include <cstdint>

namespace sky {

    class SerializationContext;

    enum class BudgetPreset : uint8_t {
        DESKTOP_HIGH = 0,
        DESKTOP_MEDIUM,
        MOBILE_HIGH,
        MOBILE_LOW,
        END
    };

    struct BudgetProfile {
        // Physical VRAM root derivation (hardware DeviceMemoryInfo * fraction, or fallback when unavailable).
        uint32_t vramFallbackTotalMiB   = 1024;
        uint32_t vramOverrideTotalMiB   = 0; // 0 = auto from hardware
        uint32_t vramMinRootMiB         = 256;
        float    vramDiscreteFraction   = 0.70F;
        float    vramUmaFraction        = 0.45F;

        // Physical system RAM root cap (MiB).
        uint32_t ramTotalCapMiB         = 2048;

        // Target frame time root (milliseconds).
        float    targetFrameMs          = 16.67F;

        // Global IO & GPU upload per-frame throughput roots.
        uint32_t ioReadMiBPerFrame      = 8;
        uint32_t ioMaxConcurrentReads   = 16;
        uint32_t gpuUploadMiBPerFrame   = 16;
        uint32_t gpuCreatesPerFrame     = 16;

        // Pressure loop hysteresis (asymmetric: escalate quickly, recover slowly).
        uint32_t pressureEscalateFrames = 3;
        uint32_t pressureRecoverFrames  = 45;

        bool operator==(const BudgetProfile &) const = default;

        static BudgetProfile MakePreset(BudgetPreset preset) noexcept;
        static bool          Reflect(SerializationContext *context);
    };

} // namespace sky
