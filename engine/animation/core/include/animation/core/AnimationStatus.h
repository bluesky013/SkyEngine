#pragma once

#include <cstdint>
#include <string>

namespace sky {

    enum class AnimationError : uint8_t {
        None = 0,
        InvalidSkeleton,
        InvalidSocket,
        InvalidChannel,
        InvalidDuration,
        InvalidPlayback,
        InvalidGraph,
        InvalidSkinning,
        MissingClip,
        UnsupportedVersion,
        InvalidAsset,
        MissingProvider,
        StaleGeneration,
        CycleDetected,
        BudgetExceeded,
        Unsupported,
        END
    };

    constexpr bool IsValidAnimationError(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimationError::END);
    }

    struct AnimationStatus {
        AnimationError error = AnimationError::None;
        std::string    message;

        explicit operator bool() const noexcept
        {
            return error == AnimationError::None;
        }

        static AnimationStatus Ok()
        {
            return {};
        }

        static AnimationStatus Error(AnimationError code, std::string msg)
        {
            return {code, std::move(msg)};
        }
    };

} // namespace sky
