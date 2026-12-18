#pragma once

#include <animation/acl/AnimationCompressedClip.h>
#include <animation/core/AnimationEvent.h>
#include <animation/core/AnimationPose.h>
#include <animation/core/AnimationStatus.h>
#include <animation/core/AnimationTypes.h>
#include <animation/core/Skeleton.h>
#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector3.h>
#include <core/name/Name.h>
#include <core/template/ReferenceObject.h>

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sky {

    template <typename T>
    struct AnimKeyTrack {
        AnimInterpolation        interpolation = AnimInterpolation::Linear;
        std::vector<AnimTimeKey> times;
        std::vector<T>           values;
        // Optional cubic Hermite tangents (empty unless CubicSpline with authored tangents).
        std::vector<T> inTangents;
        std::vector<T> outTangents;

        bool Empty() const noexcept
        {
            return times.empty();
        }
        size_t Size() const noexcept
        {
            return times.size();
        }
        void Resize(size_t n)
        {
            times.resize(n);
            values.resize(n);
        }
        AnimTimeKey LastKeyTime() const noexcept
        {
            return times.empty() ? 0 : times.back();
        }

        std::pair<size_t, size_t> FindSpan(AnimTimeKey key) const noexcept;
        bool                      CompressPlateau(float tolerance = ANIM_DIFF_TOLERANCE);
    };

    struct AnimBoneTrack {
        Name                     boneName;
        AnimKeyTrack<Vector3>    position;
        AnimKeyTrack<Vector3>    scale;
        AnimKeyTrack<Quaternion> rotation;

        AnimationStatus Validate() const;
        AnimTimeKey     GetLastKeyTime() const noexcept;
        bool            CompressPlateau(float tolerance = ANIM_DIFF_TOLERANCE);
        Transform       SampleAt(const AnimFrameTime &frameTime, const Transform &reference) const noexcept;
    };

    // Scalar float curve track (for morph/blendshape weights, material params, gameplay signals).
    struct AnimFloatCurveTrack {
        Name                  curveName;
        AnimKeyTrack<float>   keys;

        AnimationStatus Validate() const;
        float           SampleAt(const AnimFrameTime &frameTime, float defaultValue = 0.f) const noexcept;
    };

    // Pre-resolved channel-to-bone binding table for zero-hash runtime sampling.
    struct BoundClipLayout {
        uint64_t               skeletonLayout = 0;
        std::vector<BoneIndex> trackBones; // parallel to clip.GetTracks()
        bool                   useAcl = false;
    };

    class AnimationClip : public RefObject {
    public:
        explicit AnimationClip(const Name &inName = Name{}) : name(inName) {}
        ~AnimationClip() override = default;

        const Name &GetName() const noexcept { return name; }
        void        SetName(const Name &inName) { name = inName; }

        float    GetFrameRate() const noexcept { return frameRate; }
        void     SetFrameRate(float rate) noexcept { frameRate = rate; }
        uint32_t GetSourceFrameCount() const noexcept { return sourceFrameCount; }
        void     SetSourceFrameCount(uint32_t count) noexcept { sourceFrameCount = count; }
        bool     HasExplicitFrameCount() const noexcept { return sourceFrameCount > 0; }
        uint32_t GetFrameCount() const noexcept;
        float    GetDuration() const noexcept;

        // Bone tracks.
        AnimationStatus                   AddTrack(AnimBoneTrack track);
        bool                              RemoveTrack(const Name &boneName);
        AnimBoneTrack                    *FindTrackMutable(const Name &boneName) noexcept;
        const AnimBoneTrack              *FindTrack(const Name &boneName) const noexcept;
        const std::vector<AnimBoneTrack> &GetTracks() const noexcept { return tracks; }
        std::vector<AnimBoneTrack>       &GetTracksMutable() noexcept { return tracks; }

        // Scalar float curves.
        AnimationStatus                         AddCurve(AnimFloatCurveTrack curve);
        const AnimFloatCurveTrack              *FindCurve(const Name &curveName) const noexcept;
        const std::vector<AnimFloatCurveTrack> &GetCurves() const noexcept { return curves; }
        std::vector<AnimFloatCurveTrack>       &GetCurvesMutable() noexcept { return curves; }
        float                                   SampleCurve(const Name &curveName, float timeSeconds, float defaultValue = 0.f) const noexcept;

        // Event markers (kept time-sorted).
        AnimationStatus                                    AddEvent(animation::AnimEventMarker marker);
        void                                               SetEvents(std::vector<animation::AnimEventMarker> inEvents);
        const std::vector<animation::AnimEventMarker>     &GetEvents() const noexcept { return events; }

        // Optional hierarchical ACL2 compressed payload.
        bool                           HasCompressedPayload() const noexcept { return compressed.IsValid(); }
        const AnimationCompressedClip &GetCompressedPayload() const noexcept { return compressed; }
        AnimationCompressedClip       &GetCompressedPayloadMutable() noexcept { return compressed; }

        void CompressAllPlateaus(float tolerance = ANIM_DIFF_TOLERANCE);
        void Clear();
        void MoveContentsFrom(AnimationClip &&other) noexcept;

        AnimationStatus Validate() const;
        AnimationStatus Validate(const Skeleton &skeleton) const;

        // Resolve channel-to-bone indices once at bind/compile time (zero hash lookup during SampleBound).
        AnimationStatus BindToSkeleton(const Skeleton &skeleton, BoundClipLayout &outLayout) const;

        // Zero-allocation sampling using pre-bound layout (resets dst to refPos first).
        AnimationStatus SampleBound(const Skeleton           &skeleton,
                                    const BoundClipLayout    &layout,
                                    float                     timeSeconds,
                                    std::span<Transform>      outTransforms,
                                    const AnimationBoneMask  *boneMask = nullptr,
                                    AclDecompressionScratch  *scratch  = nullptr) const;

        // Convenience sampling directly into an AnimPose.
        AnimationStatus SamplePose(AnimPose &pose, float timeSeconds, AclDecompressionScratch *scratch = nullptr) const;

        // Extract incremental root motion delta between prevTime and currTime across optional loop wrap.
        Transform ExtractRootDelta(const Skeleton &skeleton,
                                   BoneIndex       rootBone,
                                   float           prevTime,
                                   float           currTime,
                                   bool            loopedWrap) const noexcept;

    private:
        Name                                      name;
        float                                     frameRate        = 30.f;
        uint32_t                                  sourceFrameCount = 0;
        std::vector<AnimBoneTrack>                tracks;
        std::vector<AnimFloatCurveTrack>          curves;
        std::vector<animation::AnimEventMarker>   events;
        AnimationCompressedClip                   compressed;
    };

    using AnimClipPtr = CounterPtr<AnimationClip>;

} // namespace sky
