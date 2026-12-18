#include <animation/authoring/AnimationClipCompressor.h>

#include <animation/acl/AnimationCompressedClip.h>
#include <animation/core/AnimationClip.h>
#include <animation/core/Skeleton.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#if SKY_ANIMATION_ACL

#include <acl/compression/compress.h>
#include <acl/compression/compression_settings.h>
#include <acl/compression/track_array.h>
#include <acl/compression/track_error.h>
#include <acl/compression/transform_error_metrics.h>
#include <acl/core/ansi_allocator.h>
#include <acl/core/compressed_tracks.h>

#include <rtm/qvvf.h>

namespace sky::animation {

    namespace {
        acl::compression_level8 MapCompressionLevel(uint8_t level) noexcept
        {
            switch (level) {
            case 0:  return acl::compression_level8::lowest;
            case 1:  return acl::compression_level8::low;
            case 2:  return acl::compression_level8::medium;
            case 3:  return acl::compression_level8::high;
            default: return acl::compression_level8::highest;
            }
        }
    } // namespace

    AnimationStatus AnimationClipCompressor::Compress(const AnimationClip          &clip,
                                                      const Skeleton               &skeleton,
                                                      const AclCompressionSettings &settings,
                                                      AnimationCompressedClip      &out)
    {
        if (!settings.enabled) {
            out.Clear();
            return AnimationStatus::Ok();
        }
        if (const auto s = clip.Validate(skeleton); !s) {
            return s;
        }
        const uint32_t numBones   = static_cast<uint32_t>(skeleton.GetNumBones());
        const uint32_t numSamples = clip.GetFrameCount();
        const float    frameRate  = clip.GetFrameRate();
        if (numBones == 0 || numBones > ANIM_MAX_BONE || numSamples == 0 || !std::isfinite(frameRate) || frameRate <= 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "clip has invalid bone count, frames, or frameRate");
        }
        if (!std::isfinite(settings.errorThreshold) || settings.errorThreshold <= 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidPlayback, "ACL errorThreshold must be positive and finite");
        }

        BoundClipLayout layout;
        if (const auto s = clip.BindToSkeleton(skeleton, layout); !s) {
            return s;
        }
        // Sample raw tracks cleanly (ignore any prior compressed payload during re-compression).
        layout.useAcl = false;

        acl::ansi_allocator allocator;
        acl::track_array_qvvf trackList(allocator, numBones);
        const auto &refPos = skeleton.GetRefPos()->transforms;

        // Pre-initialize each bone track with true parent hierarchy and default ref pose.
        for (uint32_t b = 0; b < numBones; ++b) {
            const Bone *bone = skeleton.GetBoneByIndex(static_cast<BoneIndex>(b));
            acl::track_desc_transformf desc;
            desc.output_index = b;
            desc.parent_index =
                (bone && bone->parent != INVALID_BONE_ID) ? static_cast<uint32_t>(bone->parent) : acl::k_invalid_track_index;
            desc.precision      = settings.errorThreshold;
            desc.shell_distance = 1.0f;

            acl::track_qvvf track = acl::track_qvvf::make_reserve(desc, allocator, numSamples, frameRate);
            const auto     &rt    = refPos[b];
            const rtm::qvvf refQvv =
                rtm::qvv_set(rtm::quat_normalize(rtm::quat_set(rt.rotation.x, rt.rotation.y, rt.rotation.z, rt.rotation.w)),
                             rtm::vector_set(rt.translation.x, rt.translation.y, rt.translation.z),
                             rtm::vector_set(rt.scale.x, rt.scale.y, rt.scale.z));
            for (uint32_t f = 0; f < numSamples; ++f) {
                track[f] = refQvv;
            }
            trackList[b] = std::move(track);
        }

        // Sample clip at every frame index 0..numSamples-1 using skeleton reference pose fallback.
        std::vector<Transform> framePose(numBones);
        for (uint32_t f = 0; f < numSamples; ++f) {
            const float t = static_cast<float>(f) / frameRate;
            if (const auto s = clip.SampleBound(skeleton, layout, t, framePose, nullptr, nullptr); !s) {
                return s;
            }
            for (uint32_t b = 0; b < numBones; ++b) {
                const Transform &tr = framePose[b];
                trackList[b][f]     = rtm::qvv_set(
                    rtm::quat_normalize(rtm::quat_set(tr.rotation.x, tr.rotation.y, tr.rotation.z, tr.rotation.w)),
                    rtm::vector_set(tr.translation.x, tr.translation.y, tr.translation.z),
                    rtm::vector_set(tr.scale.x, tr.scale.y, tr.scale.z));
            }
        }

        acl::compression_settings compSettings = acl::get_default_compression_settings();
        compSettings.level                     = MapCompressionLevel(settings.compressionLevel);

        acl::qvvf_transform_error_metric errorMetric;
        compSettings.error_metric = &errorMetric;

        acl::output_stats       stats;
        acl::compressed_tracks *compressedTracks = nullptr;
        const acl::error_result err = acl::compress_track_list(allocator, trackList, compSettings, compressedTracks, stats);
        if (err.any() || compressedTracks == nullptr) {
            return AnimationStatus::Error(AnimationError::InvalidAsset,
                                          std::string("ACL2 compression failed: ") + (err.c_str() ? err.c_str() : "unknown"));
        }

        const uint32_t       blobSize = compressedTracks->get_size();
        std::vector<uint8_t> blob(blobSize);
        std::memcpy(blob.data(), compressedTracks, blobSize);
        allocator.deallocate(compressedTracks, blobSize);

        AnimationCompressedClip tmp;
        if (!tmp.SetBlob(blob, numBones, numSamples, frameRate, skeleton.GetLayoutSignature())) {
            return AnimationStatus::Error(AnimationError::InvalidAsset, "ACL2 produced invalid compressed blob");
        }
        out = std::move(tmp);
        return AnimationStatus::Ok();
    }

} // namespace sky::animation

#else // SKY_ANIMATION_ACL

namespace sky::animation {

    AnimationStatus AnimationClipCompressor::Compress(const AnimationClip &,
                                                      const Skeleton &,
                                                      const AclCompressionSettings &,
                                                      AnimationCompressedClip &)
    {
        return AnimationStatus::Error(AnimationError::Unsupported, "ACL2 compression is disabled in this build");
    }

} // namespace sky::animation

#endif // SKY_ANIMATION_ACL
