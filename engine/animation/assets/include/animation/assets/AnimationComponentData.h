#pragma once

#include <animation/IAnimationInstanceControl.h>
#include <animation/core/AnimationTypes.h>
#include <core/math/Transform.h>
#include <core/math/Vector3.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <vector>

namespace sky {
    class SerializationContext;
}

namespace sky::animation {

    inline constexpr const char *kAnimationComponentName        = "AnimationComponent";
    inline constexpr const char *kSocketAttachmentComponentName = "SocketAttachmentComponent";

    enum class AnimationParamOverrideKind : uint8_t {
        Bool = 0,
        Int,
        Float,
        Vec3,
        END
    };

    constexpr bool IsValidAnimationParamOverrideKind(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AnimationParamOverrideKind::END);
    }

    struct AnimationParameterOverride {
        Uuid                       parameter;
        AnimationParamOverrideKind kind         = AnimationParamOverrideKind::Float;
        bool                       booleanValue = false;
        int32_t                    intValue     = 0;
        float                      floatValue   = 0.f;
        Vector3                    vec3Value    = VEC3_ZERO;

        bool operator==(const AnimationParameterOverride &) const = default;
    };

    struct AnimationComponentData {
        std::vector<AnimationParameterOverride> parameters;
        AnimationMode                           mode       = AnimationMode::Clip;
        Uuid                                    skeleton;
        Uuid                                    clip;
        Uuid                                    graph;
        bool                                    autoplay   = true;
        bool                                    loop       = true;
        float                                   playRate   = 1.f;
        AnimationRootPolicy                     rootPolicy = AnimationRootPolicy::KeepInPose;
        AnimLodTier                             lodTier    = AnimLodTier::Full;

        bool operator==(const AnimationComponentData &) const = default;
    };

    enum class AttachmentTargetKind : uint8_t {
        Socket = 0,
        Bone,
        END
    };

    constexpr bool IsValidAttachmentTargetKind(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AttachmentTargetKind::END);
    }

    enum class AttachmentMissingPolicy : uint8_t {
        KeepLocal = 0,
        SnapToTargetRoot,
        HideAndWarn,
        END
    };

    constexpr bool IsValidAttachmentMissingPolicy(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(AttachmentMissingPolicy::END);
    }

    struct SocketAttachmentComponentData {
        // Empty UUID resolves dynamically to the actor's parent TransformComponent actor.
        Uuid                    targetActor;
        AttachmentTargetKind    targetKind    = AttachmentTargetKind::Socket;
        std::string             targetName;
        Transform               localOffset;
        SocketScaleRule         scaleRule     = SocketScaleRule::InheritBone;
        AttachmentMissingPolicy missingPolicy = AttachmentMissingPolicy::KeepLocal;
        bool                    enabled       = true;

        bool operator==(const SocketAttachmentComponentData &) const = default;
    };

    struct AnimationWorldConfig {
        bool     parallelEval    = true;
        uint32_t serialThreshold = 4u;
        uint32_t itemsPerChunk   = 4u;

        bool operator==(const AnimationWorldConfig &) const = default;
    };

    bool ValidateAnimationWorldConfig(const AnimationWorldConfig &value, std::string &error);

    void RegisterAnimationComponentData(SerializationContext *context);

} // namespace sky::animation
