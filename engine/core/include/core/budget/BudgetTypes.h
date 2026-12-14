//
// Engine-wide core budget types (framework-free).
//

#pragma once

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

namespace sky {

    using BudgetPoolId                                = uint32_t;
    inline constexpr BudgetPoolId INVALID_BUDGET_POOL = std::numeric_limits<BudgetPoolId>::max();

    enum class BudgetKind : uint8_t {
        CAPACITY = 0,
        PER_FRAME_RATE,
        CONCURRENCY,
        TIME_SLICE,
        END
    };

    enum class BudgetPressureLevel : uint8_t {
        NOMINAL = 0,
        ELEVATED,
        HIGH,
        CRITICAL,
        END
    };

    enum class BudgetReclaimAction : uint8_t {
        NONE = 0,
        TRIM_SLACK,
        STEP_DOWN_QUALITY,
        EVICT_UNNEEDED,
        EMERGENCY_SHED,
        END
    };

    enum class BudgetReservePolicy : uint8_t {
        ENFORCED = 0, // Respect hardCap / parent headroom (default runtime path).
        EXEMPT,       // Admit regardless of cap (e.g. editor preview viewport) while still accounting real usage.
        END
    };

    struct BudgetLimits {
        uint64_t guaranteedMin   = 0;
        uint64_t softCap         = 0;
        uint64_t hardCap         = 0;
        float    weight          = 1.0F;
        uint8_t  reclaimPriority = 100; // Lower value reclaims borrowed slack first (e.g. textures=10 before geometry=20).
        bool     canBorrowSlack  = false;
    };

    struct BudgetSnapshot {
        BudgetPoolId        id              = INVALID_BUDGET_POOL;
        BudgetPoolId        parentId        = INVALID_BUDGET_POOL;
        std::string         name;
        BudgetKind          kind            = BudgetKind::CAPACITY;
        uint64_t            used            = 0;
        uint64_t            reserved        = 0;
        uint64_t            guaranteedMin   = 0;
        uint64_t            softCap         = 0;
        uint64_t            hardCap         = 0;
        uint64_t            borrowedSlack   = 0;
        uint64_t            peak            = 0;
        uint64_t            evictions       = 0;
        uint64_t            deferrals       = 0;
        float               ewmaPressure    = 0.0F;
        uint8_t             reclaimPriority = 100;
        BudgetPressureLevel level           = BudgetPressureLevel::NOMINAL;

        constexpr uint64_t Committed() const noexcept
        {
            return reserved > UINT64_MAX - used ? UINT64_MAX : used + reserved;
        }
    };

    struct BudgetReclaimTarget {
        uint64_t            reclaimBytes = 0;
        BudgetReclaimAction action       = BudgetReclaimAction::NONE;
    };

    // Explicit two-phase token returned by BudgetRegistry::TryReserve; epoch prevents stale cross-reset commits.
    struct BudgetReservation {
        BudgetPoolId poolId = INVALID_BUDGET_POOL;
        uint64_t     amount = 0;
        uint64_t     epoch  = 0;
        bool         valid  = false;

        constexpr bool IsValid() const noexcept
        {
            return valid && poolId != INVALID_BUDGET_POOL;
        }
    };

    // Global smoothed degradation directives published by BudgetCoordinator and read lock-free by worker threads.
    struct BudgetQualityDirective {
        float               textureMipBias     = 0.0F;
        float               meshLodBias        = 0.0F;
        float               particleRateScale  = 1.0F;
        float               animFullRateRatio  = 1.0F;
        uint8_t             animMaxDetailTier  = 0; // 0 = FULL allowed; higher restricts peak detail under extreme load
        float               shadowQualityScale = 1.0F;
        float               giUpdateScale      = 1.0F;
        BudgetReclaimAction vramReclaimAction  = BudgetReclaimAction::NONE;
        BudgetPressureLevel vramPressure       = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel cpuPressure        = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel thermalPressure    = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel overallPressure    = BudgetPressureLevel::NOMINAL;
    };

    namespace BudgetNames {
        inline constexpr std::string_view GPU_VRAM                = "gpu.vram";
        inline constexpr std::string_view GPU_VRAM_TEXTURES       = "gpu.vram.textures";
        inline constexpr std::string_view GPU_VRAM_TRANSIENT      = "gpu.vram.transient";
        inline constexpr std::string_view GPU_VRAM_GEOMETRY       = "gpu.vram.geometry";
        inline constexpr std::string_view GPU_VRAM_PARTICLES      = "gpu.vram.particles";
        inline constexpr std::string_view GPU_VRAM_LIGHTING       = "gpu.vram.lighting";

        inline constexpr std::string_view CPU_RAM                 = "cpu.ram";
        inline constexpr std::string_view CPU_RAM_RENDER_CACHE    = "cpu.ram.render_cache";
        inline constexpr std::string_view CPU_RAM_ANIMATION       = "cpu.ram.animation";
        inline constexpr std::string_view CPU_RAM_PARTICLES       = "cpu.ram.particles";
        inline constexpr std::string_view CPU_RAM_PHYSICS         = "cpu.ram.physics";
        inline constexpr std::string_view CPU_RAM_WORLD_STREAMING = "cpu.ram.world_streaming";
        inline constexpr std::string_view CPU_RAM_AUDIO           = "cpu.ram.audio";
        inline constexpr std::string_view CPU_RAM_SHADER_CACHE    = "cpu.ram.shader_cache";

        inline constexpr std::string_view CPU_FRAME_US            = "cpu.frame_us";
        inline constexpr std::string_view CPU_FRAME_US_ANIMATION  = "cpu.frame_us.animation";
        inline constexpr std::string_view CPU_FRAME_US_PARTICLES  = "cpu.frame_us.particles";
        inline constexpr std::string_view CPU_FRAME_US_PHYSICS    = "cpu.frame_us.physics";
        inline constexpr std::string_view CPU_FRAME_US_RENDER     = "cpu.frame_us.render_prepare";
        inline constexpr std::string_view CPU_FRAME_US_STREAMING  = "cpu.frame_us.streaming";

        inline constexpr std::string_view IO_READ_BYTES_PER_FRAME = "io.streaming.read_bytes_per_frame";
        inline constexpr std::string_view IO_CONCURRENT_READS     = "io.streaming.concurrent_reads";
        inline constexpr std::string_view GPU_UPLOAD_BYTES        = "gpu.upload.bytes_per_frame";
        inline constexpr std::string_view GPU_UPLOAD_CREATES      = "gpu.upload.creates_per_frame";

        inline constexpr std::string_view COUNT_PARTICLES_ACTIVE  = "count.particles.active";
        inline constexpr std::string_view COUNT_ANIMATION_ACTIVE  = "count.animation.active";
        inline constexpr std::string_view COUNT_AUDIO_VOICES      = "count.audio.voices";
        inline constexpr std::string_view COUNT_NAVIGATION_TILES  = "count.navigation.tiles";
    } // namespace BudgetNames

} // namespace sky
