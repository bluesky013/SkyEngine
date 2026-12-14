//
// Reflected project/platform budget configuration profile.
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
        // VRAM partitioning (total derived from hardware DeviceMemoryInfo, or fallback when unavailable).
        uint32_t vramFallbackTotalMiB      = 1024;
        uint32_t vramOverrideTotalMiB      = 0; // 0 = auto from hardware
        uint32_t vramMinTextureMiB         = 128;
        float    vramDiscreteFraction      = 0.70F;
        float    vramUmaFraction           = 0.45F;
        float    vramTextureWeight         = 0.50F;
        float    vramTransientWeight       = 0.25F;
        float    vramGeometryWeight        = 0.13F;
        float    vramParticleWeight        = 0.06F;
        float    vramLightingWeight        = 0.06F;
        bool     vramAllowTextureBorrow    = true;
        bool     vramAllowGeometryBorrow   = true;

        // System RAM caps per domain (MiB).
        uint32_t ramTotalCapMiB            = 2048;
        uint32_t ramRenderCacheMiB         = 256;
        uint32_t ramAnimationMiB           = 128;
        uint32_t ramParticlesMiB           = 64;
        uint32_t ramPhysicsMiB             = 256;
        uint32_t ramWorldStreamingMiB      = 256;
        uint32_t ramAudioMiB               = 64;
        uint32_t ramShaderCacheMiB         = 64;

        // CPU frame time budgets (milliseconds).
        float    targetFrameMs             = 16.67F;
        float    animCpuBudgetMs           = 2.00F;
        float    particleCpuBudgetMs       = 1.50F;
        float    physicsCpuBudgetMs        = 2.50F;
        float    renderPrepareCpuBudgetMs  = 3.50F;
        float    streamingCpuBudgetMs      = 0.75F;

        // IO & GPU upload per-frame throughput caps.
        uint32_t ioReadMiBPerFrame         = 8;
        uint32_t ioMaxConcurrentReads      = 16;
        uint32_t gpuUploadMiBPerFrame      = 16;
        uint32_t gpuCreatesPerFrame        = 16;

        // Logical domain count caps.
        uint32_t maxActiveParticles        = 65536;
        uint32_t maxFullRateAnimations     = 64;
        uint32_t maxAudioVoices            = 64;
        uint32_t maxNavigationTiles        = 256;

        // Pressure loop hysteresis (asymmetric: escalate quickly, recover slowly).
        uint32_t pressureEscalateFrames    = 3;
        uint32_t pressureRecoverFrames     = 45;

        bool operator==(const BudgetProfile &) const = default;

        static BudgetProfile MakePreset(BudgetPreset preset) noexcept;
        static bool          Reflect(SerializationContext *context);
    };

} // namespace sky
