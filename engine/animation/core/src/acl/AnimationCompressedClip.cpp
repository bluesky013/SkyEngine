#include <animation/acl/AnimationCompressedClip.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

#if SKY_ANIMATION_ACL

#include <acl/core/compressed_tracks.h>
#include <acl/core/sample_rounding_policy.h>
#include <acl/core/track_writer.h>
#include <acl/decompression/decompress.h>
#include <acl/decompression/decompression_settings.h>

#include <rtm/quatf.h>
#include <rtm/vector4f.h>

namespace sky {

    namespace {
        std::atomic<uint64_t> gNextAclBlobGeneration{1};
    }

    struct AclDecompressionScratch::Impl {
        acl::decompression_context<acl::decompression_settings> context;
        const acl::compressed_tracks                           *boundTracks     = nullptr;
        uint64_t                                                boundGeneration = 0;
    };

    AclDecompressionScratch::AclDecompressionScratch() : impl(std::make_unique<Impl>())
    {
    }
    AclDecompressionScratch::~AclDecompressionScratch()                                              = default;
    AclDecompressionScratch::AclDecompressionScratch(AclDecompressionScratch &&) noexcept            = default;
    AclDecompressionScratch &AclDecompressionScratch::operator=(AclDecompressionScratch &&) noexcept = default;

    void AclDecompressionScratch::Reset() noexcept
    {
        if (impl) {
            impl->boundTracks     = nullptr;
            impl->boundGeneration = 0;
        }
    }

    namespace {
        struct PoseWriter final : public acl::track_writer {
            Transform               *pose     = nullptr;
            uint32_t                 poseSize = 0;
            const AnimationBoneMask *boneMask = nullptr;

            bool ShouldSkip(uint32_t trackIndex) const noexcept
            {
                if (trackIndex >= poseSize || trackIndex >= ANIM_MAX_BONE) {
                    return true;
                }
                return boneMask != nullptr && !boneMask->CheckBit(trackIndex);
            }

            bool skip_track_rotation(uint32_t trackIndex) const { return ShouldSkip(trackIndex); }
            bool skip_track_translation(uint32_t trackIndex) const { return ShouldSkip(trackIndex); }
            bool skip_track_scale(uint32_t trackIndex) const { return ShouldSkip(trackIndex); }

            void RTM_SIMD_CALL write_rotation(uint32_t trackIndex, rtm::quatf_arg0 rotation)
            {
                if (trackIndex >= poseSize) {
                    return;
                }
                const rtm::vector4f v = rtm::quat_to_vector(rotation);
                pose[trackIndex].rotation =
                    Quaternion(rtm::vector_get_w(v), rtm::vector_get_x(v), rtm::vector_get_y(v), rtm::vector_get_z(v));
                pose[trackIndex].rotation.Normalize();
            }

            void RTM_SIMD_CALL write_translation(uint32_t trackIndex, rtm::vector4f_arg0 translation)
            {
                if (trackIndex >= poseSize) {
                    return;
                }
                pose[trackIndex].translation =
                    Vector3(rtm::vector_get_x(translation), rtm::vector_get_y(translation), rtm::vector_get_z(translation));
            }

            void RTM_SIMD_CALL write_scale(uint32_t trackIndex, rtm::vector4f_arg0 scale)
            {
                if (trackIndex >= poseSize) {
                    return;
                }
                pose[trackIndex].scale = Vector3(rtm::vector_get_x(scale), rtm::vector_get_y(scale), rtm::vector_get_z(scale));
            }
        };
    } // namespace

    AnimationCompressedClip::~AnimationCompressedClip()                                                   = default;
    AnimationCompressedClip::AnimationCompressedClip(AnimationCompressedClip &&other) noexcept            = default;
    AnimationCompressedClip &AnimationCompressedClip::operator=(AnimationCompressedClip &&other) noexcept = default;

    bool AnimationCompressedClip::SetBlob(std::span<const uint8_t> inBlob,
                                          uint32_t                 inNumBones,
                                          uint32_t                 inNumSamples,
                                          float                    inFrameRate,
                                          uint64_t                 inSkeletonLayout)
    {
        if (inBlob.size() < sizeof(acl::compressed_tracks) || inNumBones == 0 || inNumBones > ANIM_MAX_BONE ||
            inNumSamples == 0 || !std::isfinite(inFrameRate) || inFrameRate <= 0.f) {
            return false;
        }
        const size_t              blockCount = (inBlob.size() + sizeof(AlignedBlock) - 1u) / sizeof(AlignedBlock);
        std::vector<AlignedBlock> candidate(blockCount);
        std::memset(candidate.back().bytes, 0, sizeof(AlignedBlock));
        std::memcpy(candidate.data(), inBlob.data(), inBlob.size());

        const acl::compressed_tracks *tracks = acl::make_compressed_tracks(candidate.data());
        if (tracks == nullptr) {
            return false;
        }
        const uint32_t reportedSize = tracks->get_size();
        if (reportedSize < sizeof(acl::compressed_tracks) || reportedSize > inBlob.size()) {
            return false;
        }
        if (!tracks->is_valid(true).empty() || tracks->get_num_tracks() != inNumBones) {
            return false;
        }

        alignedBlob    = std::move(candidate);
        blobByteSize   = inBlob.size();
        blobGeneration = gNextAclBlobGeneration.fetch_add(1, std::memory_order_relaxed);
        numBones       = inNumBones;
        numSamples     = inNumSamples;
        frameRate      = inFrameRate;
        duration       = static_cast<float>(numSamples) / frameRate;
        skeletonLayout = inSkeletonLayout;
        return true;
    }

    void AnimationCompressedClip::Clear() noexcept
    {
        alignedBlob.clear();
        alignedBlob.shrink_to_fit();
        blobByteSize   = 0;
        blobGeneration = 0;
        numBones       = 0;
        numSamples     = 0;
        frameRate      = 0.f;
        duration       = 0.f;
        skeletonLayout = 0;
    }

    bool AnimationCompressedClip::Sample(float                    time,
                                         std::span<Transform>     pose,
                                         const AnimationBoneMask *boneMask,
                                         AclDecompressionScratch *scratch) const
    {
        if (!IsValid() || pose.size() < numBones || blobByteSize < sizeof(acl::compressed_tracks)) {
            return false;
        }
        const acl::compressed_tracks *tracks = acl::make_compressed_tracks(alignedBlob.data());
        if (tracks == nullptr || tracks->get_size() > blobByteSize || tracks->get_num_tracks() != numBones) {
            return false;
        }

        const float maxAclTime = tracks->get_finite_duration();
        const float clamped    = std::clamp(std::isfinite(time) ? time : 0.f, 0.f, maxAclTime);

        PoseWriter writer;
        writer.pose     = pose.data();
        writer.poseSize = static_cast<uint32_t>(pose.size());
        writer.boneMask = boneMask;

        if (scratch != nullptr && scratch->impl != nullptr) {
            if (scratch->impl->boundTracks != tracks || scratch->impl->boundGeneration != blobGeneration) {
                if (!scratch->impl->context.initialize(*tracks)) {
                    scratch->impl->boundTracks     = nullptr;
                    scratch->impl->boundGeneration = 0;
                    return false;
                }
                scratch->impl->boundTracks     = tracks;
                scratch->impl->boundGeneration = blobGeneration;
            }
            scratch->impl->context.seek(clamped, acl::sample_rounding_policy::none);
            scratch->impl->context.decompress_tracks(writer);
            return true;
        }

        acl::decompression_context<acl::decompression_settings> localContext;
        if (!localContext.initialize(*tracks)) {
            return false;
        }
        localContext.seek(clamped, acl::sample_rounding_policy::none);
        localContext.decompress_tracks(writer);
        return true;
    }

    std::string AnimationCompressedClip::Dump() const
    {
        return "AnimationCompressedClip bones=" + std::to_string(numBones) + " samples=" + std::to_string(numSamples) +
               " frameRate=" + std::to_string(frameRate) + " duration=" + std::to_string(duration) +
               " bytes=" + std::to_string(blobByteSize);
    }

} // namespace sky

#else // SKY_ANIMATION_ACL

namespace sky {

    struct AclDecompressionScratch::Impl {};

    AclDecompressionScratch::AclDecompressionScratch()                                               = default;
    AclDecompressionScratch::~AclDecompressionScratch()                                              = default;
    AclDecompressionScratch::AclDecompressionScratch(AclDecompressionScratch &&) noexcept            = default;
    AclDecompressionScratch &AclDecompressionScratch::operator=(AclDecompressionScratch &&) noexcept = default;
    void                     AclDecompressionScratch::Reset() noexcept {}

    AnimationCompressedClip::~AnimationCompressedClip()                                                   = default;
    AnimationCompressedClip::AnimationCompressedClip(AnimationCompressedClip &&other) noexcept            = default;
    AnimationCompressedClip &AnimationCompressedClip::operator=(AnimationCompressedClip &&other) noexcept = default;

    bool AnimationCompressedClip::SetBlob(std::span<const uint8_t> inBlob,
                                          uint32_t                 inNumBones,
                                          uint32_t                 inNumSamples,
                                          float                    inFrameRate,
                                          uint64_t                 inSkeletonLayout)
    {
        if (inBlob.empty() || inNumBones == 0 || inNumBones > ANIM_MAX_BONE || inNumSamples == 0 ||
            !std::isfinite(inFrameRate) || inFrameRate <= 0.f) {
            return false;
        }
        const size_t              blockCount = (inBlob.size() + sizeof(AlignedBlock) - 1u) / sizeof(AlignedBlock);
        std::vector<AlignedBlock> candidate(blockCount);
        std::memset(candidate.back().bytes, 0, sizeof(AlignedBlock));
        std::memcpy(candidate.data(), inBlob.data(), inBlob.size());
        alignedBlob    = std::move(candidate);
        blobByteSize   = inBlob.size();
        blobGeneration = 1;
        numBones       = inNumBones;
        numSamples     = inNumSamples;
        frameRate      = inFrameRate;
        duration       = static_cast<float>(numSamples) / frameRate;
        skeletonLayout = inSkeletonLayout;
        return true;
    }

    void AnimationCompressedClip::Clear() noexcept
    {
        alignedBlob.clear();
        alignedBlob.shrink_to_fit();
        blobByteSize   = 0;
        blobGeneration = 0;
        numBones       = 0;
        numSamples     = 0;
        frameRate      = 0.f;
        duration       = 0.f;
        skeletonLayout = 0;
    }

    bool AnimationCompressedClip::Sample(float, std::span<Transform>, const AnimationBoneMask *, AclDecompressionScratch *) const
    {
        return false;
    }

    std::string AnimationCompressedClip::Dump() const
    {
        return "AnimationCompressedClip (ACL disabled)";
    }

} // namespace sky

#endif // SKY_ANIMATION_ACL
