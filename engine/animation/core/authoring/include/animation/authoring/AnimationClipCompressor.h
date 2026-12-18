#pragma once

#include <animation/core/AnimationStatus.h>

#include <cstdint>

namespace sky {
    class AnimationClip;
    class AnimationCompressedClip;
    class Skeleton;
} // namespace sky

namespace sky::animation {

    struct AclCompressionSettings {
        // Maximum hierarchical reconstruction error threshold in meters.
        float   errorThreshold   = 0.005f;
        // 0=Lowest, 1=Low, 2=Medium, 3=High, 4=Highest.
        uint8_t compressionLevel = 2;
        bool    enabled          = true;
    };

    // Offline/cook-time hierarchical ACL2 compressor (lives in Animation.Authoring.Static;
    // runtime targets never link ACL compression or optimization headers).
    class AnimationClipCompressor {
    public:
        static AnimationStatus Compress(const AnimationClip          &clip,
                                        const Skeleton               &skeleton,
                                        const AclCompressionSettings &settings,
                                        AnimationCompressedClip      &out);
    };

} // namespace sky::animation
