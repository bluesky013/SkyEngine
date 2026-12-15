//
// Reusable, domain-agnostic budgeting primitives:
// significance ranking, hysteresis state machine, LRU eviction planner,
// and staggered update-rate / LOD / feature-mask detail planner.
//

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sky {

    // Ordered highest to lowest priority; each class occupies a monotonic score band in [0, 1].
    enum class SignificanceClass : uint8_t {
        CRITICAL = 0,
        HERO,
        GAMEPLAY,
        AMBIENT,
        BACKGROUND,
        END
    };

    struct SignificanceInput {
        SignificanceClass priorityClass  = SignificanceClass::GAMEPLAY;
        float             screenCoverage = 0.0F; // [0, 1] projected screen fraction
        float             distance       = 0.0F; // world units from primary focus
        float             maxDistance    = 250.0F;
        float             userWeight     = 1.0F;
        bool              visible        = true;
    };

    float ComputeSignificance(const SignificanceInput &input) noexcept;

    // Asymmetric hysteresis: upgrades immediately, downgrades/unloads only after stable frames and minResidentFrames.
    template <typename LevelT>
    class HysteresisController {
    public:
        struct Config {
            uint32_t downgradeFrames   = 30;
            uint32_t unloadFrames      = 60;
            uint32_t minResidentFrames = 30;
        };

        explicit HysteresisController(LevelT initial = LevelT{}, LevelT unloaded = LevelT{}) noexcept
            : current_(initial), unloaded_(unloaded)
        {
        }

        LevelT   Current() const noexcept { return current_; }
        uint32_t AgeFrames() const noexcept { return ageFrames_; }

        bool Update(LevelT desired, const Config &config) noexcept
        {
            ++ageFrames_;
            if (desired == current_) {
                framesLower_    = 0;
                framesUnloaded_ = 0;
                return false;
            }
            if (desired > current_) {
                current_        = desired;
                framesLower_    = 0;
                framesUnloaded_ = 0;
                ageFrames_      = 0;
                return true;
            }

            if (desired == unloaded_) {
                framesLower_ = 0;
                ++framesUnloaded_;
                if (framesUnloaded_ >= config.unloadFrames && ageFrames_ >= config.minResidentFrames) {
                    current_        = unloaded_;
                    framesUnloaded_ = 0;
                    ageFrames_      = 0;
                    return true;
                }
                return false;
            }

            framesUnloaded_ = 0;
            ++framesLower_;
            if (framesLower_ >= config.downgradeFrames && ageFrames_ >= config.minResidentFrames) {
                current_     = desired;
                framesLower_ = 0;
                ageFrames_   = 0;
                return true;
            }
            return false;
        }

        void ForceLevel(LevelT level) noexcept
        {
            current_        = level;
            framesLower_    = 0;
            framesUnloaded_ = 0;
            ageFrames_      = 0;
        }

    private:
        LevelT   current_{};
        LevelT   unloaded_{};
        uint32_t framesLower_    = 0;
        uint32_t framesUnloaded_ = 0;
        uint32_t ageFrames_      = 0;
    };

    struct EvictionCandidate {
        uint64_t key            = 0;
        uint64_t reclaimBytes   = 0;
        uint64_t lastUsedFrame  = 0;
        uint32_t ageFrames      = 0;
        float    priority       = 0.0F; // lower priority evicted first
        bool     unneeded       = false;
        bool     overQuality    = false;
        bool     pinned         = false;
        bool     alwaysResident = false;
    };

    // Returns indices into `candidates` to evict in deterministic order until `neededBytes` is satisfied.
    std::vector<size_t> PlanEvictions(uint64_t                           neededBytes,
                                      uint32_t                           minResidentFrames,
                                      std::span<const EvictionCandidate> candidates);

    // Ordered finest to coarsest generic detail tier (shared across Animation, Particle, AI, etc.).
    enum class DetailTier : uint8_t {
        FULL = 0,
        REDUCED,
        MINIMAL,
        FROZEN,
        END
    };

    inline constexpr size_t DETAIL_TIER_COUNT = static_cast<size_t>(DetailTier::END);

    // Caller-defined domain feature bitmasks per DetailTier (e.g. Animation op/IK/MotionMatching bits or Particle module bits).
    struct DetailFeatureProfile {
        std::array<uint32_t, DETAIL_TIER_COUNT> defaultMasks      = {0xFFFFFFFFu, 0x0Fu, 0x01u, 0x00u};
        std::array<uint32_t, DETAIL_TIER_COUNT> highPriorityMasks = {0xFFFFFFFFu, 0x1Fu, 0x03u, 0x00u};
    };

    struct DetailInstanceInput {
        uint64_t          stableKey             = 0; // Used for deterministic phase staggering across frames
        SignificanceClass priorityClass         = SignificanceClass::GAMEPLAY;
        float             significance          = 0.5F;
        uint32_t          fullCostUs            = 50;
        DetailTier        maxAllowedDegradation = DetailTier::FROZEN;
        bool              visible               = true;
        bool              keepClockWhenFrozen   = true;
        bool              exemptFromThrottling  = false; // True for editor preview viewports; stays FULL without consuming scene budget
    };

    struct DetailAssignment {
        uint64_t   stableKey          = 0;
        DetailTier tier               = DetailTier::FULL;
        uint8_t    tickInterval       = 1;           // 1 = every frame, 2 = half-rate, 4 = quarter-rate, 0 = frozen
        uint8_t    tickPhase          = 0;           // [0, tickInterval - 1]
        uint8_t    detailLod          = 0;           // Generic 0..3 LOD index (domains map to boneLodLevel, particle LOD, etc.)
        bool       shouldTickNow      = true;        // True on frames matching staggered phase
        bool       interpolateSkipped = false;
        bool       advanceClockOnly   = false;
        uint32_t   enabledFeatureMask = 0xFFFFFFFFu; // Domain-defined feature bitmask from DetailFeatureProfile
    };

    struct DetailBudgetPlanParams {
        uint64_t             frameIndex       = 0;
        uint64_t             cpuBudgetUs      = 2000;
        uint32_t             maxFullRateCount = 64;
        float                throttleScale    = 1.0F; // [0.1, 1.0] from BudgetPressureState::computeScale
        uint8_t              forcedMinTier    = 0;    // 0 = FULL allowed; raises floor under critical pressure
        DetailFeatureProfile featureProfile;
    };

    // Assigns staggered update rates, generic detailLod, and caller-defined feature masks in significance order.
    std::vector<DetailAssignment> PlanDetailAssignments(const DetailBudgetPlanParams         &params,
                                                        std::span<const DetailInstanceInput>  instances);

    uint32_t ResolveFeatureMask(const DetailFeatureProfile &profile,
                                DetailTier                  tier,
                                SignificanceClass           priorityClass = SignificanceClass::GAMEPLAY) noexcept;
    uint8_t  DefaultDetailLodForTier(DetailTier tier) noexcept;

} // namespace sky
