#pragma once

#include <core/math/Math.h>
#include <core/math/Vector3.h>
#include <core/name/Name.h>
#include <core/platform/Platform.h>
#include <core/util/ArrayBitFlag.h>

#include <cstdint>
#include <limits>
#include <variant>

namespace sky {

    static constexpr uint32_t ANIM_INVALID  = ~0u;
    static constexpr uint32_t ANIM_MAX_BONE = 256u;

    static constexpr float ANIM_BLEND_WEIGHT_THRESHOLD     = 1e-5f;
    static constexpr float ANIM_INV_BLEND_WEIGHT_THRESHOLD = 1.f - ANIM_BLEND_WEIGHT_THRESHOLD;
    static constexpr float ANIM_DIFF_TOLERANCE             = 1e-6f;

    using BoneIndex                        = uint16_t;
    static constexpr BoneIndex INVALID_BONE_ID = std::numeric_limits<BoneIndex>::max();

    using AnimationBoneMask = ArrayBit<uint32_t, ANIM_MAX_BONE>;
    using AnimTimeKey       = int32_t;

    // Unified runtime animation parameter value (Bool / Int / Float / Vector3).
    using AnimationParam = std::variant<bool, int32_t, float, Vector3>;

    enum class AnimInterpolation : uint8_t {
        Linear = 0,
        Step,
        CubicSpline,
        END
    };

    constexpr bool IsValidAnimInterpolation(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimInterpolation::END);
    }

    enum class PoseBlendMode : uint8_t {
        Override = 0,
        LocalAdditive,
        MeshSpaceAdditive,
        END
    };

    constexpr bool IsValidPoseBlendMode(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(PoseBlendMode::END);
    }

    enum class SocketScaleRule : uint8_t {
        InheritBone = 0,
        IgnoreBoneScale,
        UnitScale,
        END
    };

    constexpr bool IsValidSocketScaleRule(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(SocketScaleRule::END);
    }

    enum class PoseContributionStage : uint8_t {
        PreIK = 0,
        IK,
        PostIK,
        PhysicsSecondary,
        FinalOverride,
        END
    };

    constexpr bool IsValidPoseContributionStage(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(PoseContributionStage::END);
    }

    enum class PoseContributorThreading : uint8_t {
        MainThreadOnly = 0,
        WorkerThreadSafe,
        END
    };

    constexpr bool IsValidPoseContributorThreading(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(PoseContributorThreading::END);
    }

    enum class AnimLodTier : uint8_t {
        Full = 0,
        ReducedRate,
        ClockOnly,
        END
    };

    constexpr bool IsValidAnimLodTier(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimLodTier::END);
    }

    struct AnimFrameTime {
        AnimTimeKey frame    = 0;
        float       subFrame = 0.f;

        explicit operator float() const noexcept
        {
            return static_cast<float>(frame) + subFrame;
        }
    };

} // namespace sky
