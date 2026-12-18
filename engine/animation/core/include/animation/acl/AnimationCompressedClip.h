#pragma once

#include <animation/core/AnimationTypes.h>
#include <core/math/Transform.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace sky {

    // Per-workspace / per-worker reusable ACL decompression context (zero allocation on steady-state Sample).
    class AclDecompressionScratch {
    public:
        AclDecompressionScratch();
        ~AclDecompressionScratch();
        AclDecompressionScratch(AclDecompressionScratch &&) noexcept;
        AclDecompressionScratch &operator=(AclDecompressionScratch &&) noexcept;
        AclDecompressionScratch(const AclDecompressionScratch &)            = delete;
        AclDecompressionScratch &operator=(const AclDecompressionScratch &) = delete;

        void Reset() noexcept;

    private:
        friend class AnimationCompressedClip;
        struct Impl;
        std::unique_ptr<Impl> impl;
    };

    // Runtime ACL2 compressed clip (decompression-only; compression lives in Animation.Authoring.Static).
    class AnimationCompressedClip {
    public:
        AnimationCompressedClip() = default;
        ~AnimationCompressedClip();

        AnimationCompressedClip(AnimationCompressedClip &&other) noexcept;
        AnimationCompressedClip &operator=(AnimationCompressedClip &&other) noexcept;
        AnimationCompressedClip(const AnimationCompressedClip &)            = delete;
        AnimationCompressedClip &operator=(const AnimationCompressedClip &) = delete;

        bool IsValid() const noexcept
        {
            return blobByteSize > 0 && !alignedBlob.empty() && numBones > 0 && numBones <= ANIM_MAX_BONE &&
                   numSamples > 0 && frameRate > 0.f;
        }

        float                    GetDuration() const noexcept { return duration; }
        float                    GetFrameRate() const noexcept { return frameRate; }
        uint32_t                 GetNumBones() const noexcept { return numBones; }
        uint32_t                 GetNumSamples() const noexcept { return numSamples; }
        uint64_t                 GetSkeletonLayout() const noexcept { return skeletonLayout; }
        std::span<const uint8_t> GetBlob() const noexcept
        {
            return blobByteSize > 0 ? std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(alignedBlob.data()), blobByteSize)
                                    : std::span<const uint8_t>{};
        }

        // Copies into 16-byte aligned storage and validates ACL header/size/hash; leaves existing state untouched on failure.
        bool SetBlob(std::span<const uint8_t> inBlob,
                     uint32_t                 inNumBones,
                     uint32_t                 inNumSamples,
                     float                    inFrameRate,
                     uint64_t                 inSkeletonLayout = 0);
        void Clear() noexcept;

        // Decompresses every (or masked) bone at `time` into pose[0..numBones).
        // When `scratch` is supplied, reuses the initialized ACL decompression context.
        bool Sample(float                    time,
                    std::span<Transform>     pose,
                    const AnimationBoneMask *boneMask = nullptr,
                    AclDecompressionScratch *scratch  = nullptr) const;

        std::string Dump() const;

    private:
        struct alignas(16) AlignedBlock {
            uint8_t bytes[16];
        };

        std::vector<AlignedBlock> alignedBlob;
        size_t                    blobByteSize   = 0;
        uint64_t                  blobGeneration = 0;
        uint32_t                  numBones       = 0;
        uint32_t                  numSamples     = 0;
        float                     frameRate      = 0.f;
        float                     duration       = 0.f;
        uint64_t                  skeletonLayout = 0;
    };

} // namespace sky
