#pragma once

#include <aurora/renderer/ISkeletalPoseSource.h>
#include <aurora/resource/Skin.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace sky::aurora {

    inline constexpr std::string_view SKELETON_ASSET_TYPE = "AuroraSkeleton";

    struct SkeletalRigLayoutResult {
        SkeletalPoseState  state = SkeletalPoseState::Pending;
        std::string        diagnostic;
        SkeletalRigVersion version;
        SkinTargetLayout   targetLayout;
    };

    class ISkeletalRigSource {
    public:
        virtual ~ISkeletalRigSource()                                                = default;
        virtual SkeletalRigLayoutResult ResolveRig(const Uuid &skeletonAssetId) const = 0;
        virtual uint64_t                GetChangeSerial() const
        {
            return 0;
        }
    };

} // namespace sky::aurora
