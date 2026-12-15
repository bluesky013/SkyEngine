//
// Engine-wide core budget types (framework-free, domain-agnostic).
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
        uint64_t guaranteedMin       = 0;
        uint64_t softCap             = 0;
        uint64_t hardCap             = 0;
        float    weight              = 1.0F;
        uint8_t  reclaimPriority     = 100;   // Lower value reclaims first when parent pool requires memory back.
        bool     canBorrowSlack      = false; // May exceed own hardCap up to idle parent headroom.
        bool     deriveCapFromParent = false; // Automatically derive hardCap/softCap from parent cap by weight.
    };

    struct BudgetSnapshot {
        BudgetPoolId        id                  = INVALID_BUDGET_POOL;
        BudgetPoolId        parentId            = INVALID_BUDGET_POOL;
        std::string         name;
        BudgetKind          kind                = BudgetKind::CAPACITY;
        uint64_t            used                = 0;
        uint64_t            reserved            = 0;
        uint64_t            guaranteedMin       = 0;
        uint64_t            softCap             = 0;
        uint64_t            hardCap             = 0;
        uint64_t            borrowedSlack       = 0;
        uint64_t            peak                = 0;
        uint64_t            evictions           = 0;
        uint64_t            deferrals           = 0;
        float               ewmaPressure        = 0.0F;
        uint8_t             reclaimPriority     = 100;
        bool                deriveCapFromParent = false;
        BudgetPressureLevel level               = BudgetPressureLevel::NOMINAL;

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

    // Domain-agnostic global pressure signals packed into a single 64-bit atomic for wait-free worker reads.
    // Each subsystem translates these signals + its own ComputeReclaimTarget into domain actions (mipBias, LOD, rate, etc.).
    struct BudgetPressureState {
        BudgetPressureLevel vramPressure        = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel ramPressure         = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel cpuPressure         = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel gpuPressure         = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel thermalPressure     = BudgetPressureLevel::NOMINAL;
        BudgetPressureLevel overallPressure     = BudgetPressureLevel::NOMINAL;
        BudgetReclaimAction vramReclaimAction   = BudgetReclaimAction::NONE;
        uint8_t             forcedMinDetailTier = 0;    // Generic floor in [0, 3] for DetailTier planners.
        float               vramScale           = 1.0F; // [0.0, 1.0] smooth scale (quantized to 0.001).
        float               ramScale            = 1.0F; // [0.0, 1.0] smooth scale (quantized to 0.001).
        float               computeScale        = 1.0F; // [0.0, 1.0] smooth scale driven by CPU/GPU/Thermal.
    };

    // Physical/platform root pool names owned by Core/Framework. Domain child pool names are defined by each subsystem.
    namespace BudgetRootNames {
        inline constexpr std::string_view GPU_VRAM                = "gpu.vram";
        inline constexpr std::string_view CPU_RAM                 = "cpu.ram";
        inline constexpr std::string_view CPU_FRAME_US            = "cpu.frame_us";
        inline constexpr std::string_view IO_READ_BYTES_PER_FRAME = "io.streaming.read_bytes_per_frame";
        inline constexpr std::string_view IO_CONCURRENT_READS     = "io.streaming.concurrent_reads";
        inline constexpr std::string_view GPU_UPLOAD_BYTES        = "gpu.upload.bytes_per_frame";
        inline constexpr std::string_view GPU_UPLOAD_CREATES      = "gpu.upload.creates_per_frame";
    } // namespace BudgetRootNames

} // namespace sky
