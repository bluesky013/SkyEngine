#include <animation/core/AnimationClip.h>

#include <animation/core/AnimationMath.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace sky {

    namespace {
        template <typename T>
        bool DiffExceeds(const T &a, const T &b, float tol) noexcept;

        template <>
        bool DiffExceeds<float>(const float &a, const float &b, float tol) noexcept
        {
            return std::abs(a - b) >= tol;
        }
        template <>
        bool DiffExceeds<Vector3>(const Vector3 &a, const Vector3 &b, float tol) noexcept
        {
            return std::abs(a.x - b.x) >= tol || std::abs(a.y - b.y) >= tol || std::abs(a.z - b.z) >= tol;
        }
        template <>
        bool DiffExceeds<Quaternion>(const Quaternion &a, const Quaternion &b, float tol) noexcept
        {
            const Quaternion aligned = animation::AlignHemisphere(b, a);
            return std::abs(a.x - aligned.x) >= tol || std::abs(a.y - aligned.y) >= tol ||
                   std::abs(a.z - aligned.z) >= tol || std::abs(a.w - aligned.w) >= tol;
        }

        template <typename T>
        AnimationStatus ValidateKeyTrack(const AnimKeyTrack<T> &track, const char *label)
        {
            if (!IsValidAnimInterpolation(static_cast<uint32_t>(track.interpolation))) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " has invalid interpolation mode");
            }
            if (track.times.size() != track.values.size()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " times/values count mismatch");
            }
            if (!track.inTangents.empty() && track.inTangents.size() != track.times.size()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " inTangents count mismatch");
            }
            if (!track.outTangents.empty() && track.outTangents.size() != track.times.size()) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " outTangents count mismatch");
            }
            for (size_t i = 0; i < track.times.size(); ++i) {
                if (track.times[i] < 0) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " key time cannot be negative");
                }
                if (i > 0 && track.times[i] <= track.times[i - 1]) {
                    return AnimationStatus::Error(AnimationError::InvalidChannel, std::string(label) + " key times must be strictly increasing");
                }
            }
            return AnimationStatus::Ok();
        }

        float SampleScalarTrack(const AnimKeyTrack<float> &track, const AnimFrameTime &ft, float fallback) noexcept
        {
            if (track.Empty()) {
                return fallback;
            }
            const auto [i0, i1] = track.FindSpan(ft.frame);
            if (i0 == i1 || track.interpolation == AnimInterpolation::Step) {
                return track.values[i0];
            }
            const float span = static_cast<float>(track.times[i1] - track.times[i0]);
            if (span <= 0.f) {
                return track.values[i0];
            }
            const float alpha = std::clamp((static_cast<float>(ft) - static_cast<float>(track.times[i0])) / span, 0.f, 1.f);
            if (track.interpolation == AnimInterpolation::CubicSpline &&
                track.outTangents.size() == track.values.size() && track.inTangents.size() == track.values.size()) {
                return animation::CubicHermiteFloat(
                    track.values[i0], track.outTangents[i0], track.values[i1], track.inTangents[i1], alpha, span);
            }
            return track.values[i0] + (track.values[i1] - track.values[i0]) * alpha;
        }

        Vector3 SampleVec3Track(const AnimKeyTrack<Vector3> &track, const AnimFrameTime &ft, const Vector3 &fallback) noexcept
        {
            if (track.Empty()) {
                return fallback;
            }
            const auto [i0, i1] = track.FindSpan(ft.frame);
            if (i0 == i1 || track.interpolation == AnimInterpolation::Step) {
                return track.values[i0];
            }
            const float span = static_cast<float>(track.times[i1] - track.times[i0]);
            if (span <= 0.f) {
                return track.values[i0];
            }
            const float alpha = std::clamp((static_cast<float>(ft) - static_cast<float>(track.times[i0])) / span, 0.f, 1.f);
            if (track.interpolation == AnimInterpolation::CubicSpline &&
                track.outTangents.size() == track.values.size() && track.inTangents.size() == track.values.size()) {
                return animation::CubicHermiteVec3(
                    track.values[i0], track.outTangents[i0], track.values[i1], track.inTangents[i1], alpha, span);
            }
            return track.values[i0] + (track.values[i1] - track.values[i0]) * alpha;
        }

        Quaternion SampleQuatTrack(const AnimKeyTrack<Quaternion> &track, const AnimFrameTime &ft, const Quaternion &fallback) noexcept
        {
            if (track.Empty()) {
                return fallback;
            }
            const auto [i0, i1] = track.FindSpan(ft.frame);
            if (i0 == i1 || track.interpolation == AnimInterpolation::Step) {
                Quaternion q = track.values[i0];
                q.Normalize();
                return q;
            }
            const float span = static_cast<float>(track.times[i1] - track.times[i0]);
            if (span <= 0.f) {
                Quaternion q = track.values[i0];
                q.Normalize();
                return q;
            }
            const float alpha = std::clamp((static_cast<float>(ft) - static_cast<float>(track.times[i0])) / span, 0.f, 1.f);
            return animation::SlerpShortest(track.values[i0], track.values[i1], alpha);
        }
    } // namespace

    template <typename T>
    std::pair<size_t, size_t> AnimKeyTrack<T>::FindSpan(AnimTimeKey key) const noexcept
    {
        if (times.empty()) {
            return {0, 0};
        }
        const auto it = std::upper_bound(times.begin(), times.end(), key);
        if (it == times.begin()) {
            return {0, 0};
        }
        if (it == times.end()) {
            const size_t last = times.size() - 1;
            return {last, last};
        }
        const size_t idx = static_cast<size_t>(it - times.begin());
        return {idx - 1, idx};
    }

    template <typename T>
    bool AnimKeyTrack<T>::CompressPlateau(float tolerance)
    {
        if (times.size() != values.size()) {
            return false;
        }
        if (values.size() <= 2 || !inTangents.empty() || !outTangents.empty()) {
            return true;
        }
        std::vector<AnimTimeKey> newTimes;
        std::vector<T>           newValues;
        newTimes.reserve(times.size());
        newValues.reserve(values.size());

        newTimes.push_back(times[0]);
        newValues.push_back(values[0]);

        for (size_t i = 1; i < values.size(); ++i) {
            if (DiffExceeds(values[i], newValues.back(), tolerance)) {
                if (times[i - 1] != newTimes.back()) {
                    newTimes.push_back(times[i - 1]);
                    newValues.push_back(values[i - 1]);
                }
                newTimes.push_back(times[i]);
                newValues.push_back(values[i]);
            }
        }
        times.swap(newTimes);
        values.swap(newValues);
        return true;
    }

    template struct AnimKeyTrack<float>;
    template struct AnimKeyTrack<Vector3>;
    template struct AnimKeyTrack<Quaternion>;

    AnimationStatus AnimBoneTrack::Validate() const
    {
        if (boneName.GetStr().empty()) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "bone track name cannot be empty");
        }
        if (const auto s = ValidateKeyTrack(position, "position"); !s) {
            return s;
        }
        if (const auto s = ValidateKeyTrack(scale, "scale"); !s) {
            return s;
        }
        if (const auto s = ValidateKeyTrack(rotation, "rotation"); !s) {
            return s;
        }
        for (const auto &p : position.values) {
            if (!animation::IsFiniteVec3(p)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "position key contains non-finite values");
            }
        }
        for (const auto &t : position.inTangents) {
            if (!animation::IsFiniteVec3(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "position inTangent contains non-finite values");
            }
        }
        for (const auto &t : position.outTangents) {
            if (!animation::IsFiniteVec3(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "position outTangent contains non-finite values");
            }
        }
        for (const auto &sc : scale.values) {
            if (!animation::IsFiniteVec3(sc)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "scale key contains non-finite values");
            }
        }
        for (const auto &t : scale.inTangents) {
            if (!animation::IsFiniteVec3(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "scale inTangent contains non-finite values");
            }
        }
        for (const auto &t : scale.outTangents) {
            if (!animation::IsFiniteVec3(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "scale outTangent contains non-finite values");
            }
        }
        for (const auto &q : rotation.values) {
            if (!animation::IsFiniteQuat(q) || q.Dot(q) <= 1e-8f) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation key is non-finite or zero-length");
            }
        }
        for (const auto &t : rotation.inTangents) {
            if (!animation::IsFiniteQuat(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation inTangent contains non-finite values");
            }
        }
        for (const auto &t : rotation.outTangents) {
            if (!animation::IsFiniteQuat(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "rotation outTangent contains non-finite values");
            }
        }
        return AnimationStatus::Ok();
    }

    AnimTimeKey AnimBoneTrack::GetLastKeyTime() const noexcept
    {
        return std::max({position.LastKeyTime(), scale.LastKeyTime(), rotation.LastKeyTime()});
    }

    bool AnimBoneTrack::CompressPlateau(float tolerance)
    {
        return position.CompressPlateau(tolerance) && scale.CompressPlateau(tolerance) && rotation.CompressPlateau(tolerance);
    }

    Transform AnimBoneTrack::SampleAt(const AnimFrameTime &frameTime, const Transform &reference) const noexcept
    {
        Transform out   = reference;
        out.translation = SampleVec3Track(position, frameTime, reference.translation);
        out.scale       = SampleVec3Track(scale, frameTime, reference.scale);
        out.rotation    = SampleQuatTrack(rotation, frameTime, reference.rotation);
        return out;
    }

    AnimationStatus AnimFloatCurveTrack::Validate() const
    {
        if (curveName.GetStr().empty()) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "curve name cannot be empty");
        }
        if (const auto s = ValidateKeyTrack(keys, "curve"); !s) {
            return s;
        }
        for (const float v : keys.values) {
            if (!std::isfinite(v)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "curve key contains non-finite value");
            }
        }
        for (const float t : keys.inTangents) {
            if (!std::isfinite(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "curve inTangent contains non-finite value");
            }
        }
        for (const float t : keys.outTangents) {
            if (!std::isfinite(t)) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "curve outTangent contains non-finite value");
            }
        }
        return AnimationStatus::Ok();
    }

    float AnimFloatCurveTrack::SampleAt(const AnimFrameTime &frameTime, float defaultValue) const noexcept
    {
        return SampleScalarTrack(keys, frameTime, defaultValue);
    }

    uint32_t AnimationClip::GetFrameCount() const noexcept
    {
        if (sourceFrameCount > 0) {
            return sourceFrameCount;
        }
        if (compressed.IsValid()) {
            return compressed.GetNumSamples();
        }
        bool        hasKeys = false;
        AnimTimeKey lastKey = 0;
        for (const auto &t : tracks) {
            if (!t.position.Empty() || !t.scale.Empty() || !t.rotation.Empty()) {
                hasKeys = true;
                lastKey = std::max(lastKey, t.GetLastKeyTime());
            }
        }
        for (const auto &c : curves) {
            if (!c.keys.Empty()) {
                hasKeys = true;
                lastKey = std::max(lastKey, c.keys.LastKeyTime());
            }
        }
        return hasKeys ? static_cast<uint32_t>(lastKey) + 1u : 0u;
    }

    float AnimationClip::GetDuration() const noexcept
    {
        if (!std::isfinite(frameRate) || frameRate <= 0.f) {
            return 0.f;
        }
        return static_cast<float>(GetFrameCount()) / frameRate;
    }

    AnimationStatus AnimationClip::AddTrack(AnimBoneTrack track)
    {
        if (const auto s = track.Validate(); !s) {
            return s;
        }
        if (FindTrack(track.boneName) != nullptr) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "duplicate bone track: " + std::string(track.boneName.GetStr()));
        }
        tracks.push_back(std::move(track));
        return AnimationStatus::Ok();
    }

    bool AnimationClip::RemoveTrack(const Name &boneName)
    {
        const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const AnimBoneTrack &t) { return t.boneName == boneName; });
        if (it == tracks.end()) {
            return false;
        }
        tracks.erase(it);
        return true;
    }

    AnimBoneTrack *AnimationClip::FindTrackMutable(const Name &boneName) noexcept
    {
        const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const AnimBoneTrack &t) { return t.boneName == boneName; });
        return it != tracks.end() ? &(*it) : nullptr;
    }

    const AnimBoneTrack *AnimationClip::FindTrack(const Name &boneName) const noexcept
    {
        const auto it = std::find_if(tracks.begin(), tracks.end(), [&](const AnimBoneTrack &t) { return t.boneName == boneName; });
        return it != tracks.end() ? &(*it) : nullptr;
    }

    AnimationStatus AnimationClip::AddCurve(AnimFloatCurveTrack curve)
    {
        if (const auto s = curve.Validate(); !s) {
            return s;
        }
        if (FindCurve(curve.curveName) != nullptr) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "duplicate float curve: " + std::string(curve.curveName.GetStr()));
        }
        curves.push_back(std::move(curve));
        return AnimationStatus::Ok();
    }

    const AnimFloatCurveTrack *AnimationClip::FindCurve(const Name &curveName) const noexcept
    {
        const auto it = std::find_if(curves.begin(), curves.end(), [&](const AnimFloatCurveTrack &c) { return c.curveName == curveName; });
        return it != curves.end() ? &(*it) : nullptr;
    }

    float AnimationClip::SampleCurve(const Name &curveName, float timeSeconds, float defaultValue) const noexcept
    {
        const auto *curve = FindCurve(curveName);
        if (curve == nullptr) {
            return defaultValue;
        }
        return curve->SampleAt(animation::ConvertTimeToFrame(timeSeconds, frameRate), defaultValue);
    }

    AnimationStatus AnimationClip::AddEvent(animation::AnimEventMarker marker)
    {
        if (marker.name.GetStr().empty() || !std::isfinite(marker.time) || marker.time < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "invalid animation event marker");
        }
        events.push_back(std::move(marker));
        std::stable_sort(events.begin(), events.end(), [](const auto &a, const auto &b) { return a.time < b.time; });
        return AnimationStatus::Ok();
    }

    void AnimationClip::SetEvents(std::vector<animation::AnimEventMarker> inEvents)
    {
        events = std::move(inEvents);
        std::stable_sort(events.begin(), events.end(), [](const auto &a, const auto &b) {
            const bool fa = std::isfinite(a.time);
            const bool fb = std::isfinite(b.time);
            if (fa != fb) {
                return fa;
            }
            return fa ? (a.time < b.time) : false;
        });
    }

    void AnimationClip::CompressAllPlateaus(float tolerance)
    {
        if (sourceFrameCount == 0) {
            sourceFrameCount = GetFrameCount();
        }
        for (auto &t : tracks) {
            t.CompressPlateau(tolerance);
        }
        for (auto &c : curves) {
            c.keys.CompressPlateau(tolerance);
        }
    }

    void AnimationClip::Clear()
    {
        name             = Name{};
        frameRate        = 30.f;
        sourceFrameCount = 0;
        tracks.clear();
        curves.clear();
        events.clear();
        compressed.Clear();
    }

    void AnimationClip::MoveContentsFrom(AnimationClip &&other) noexcept
    {
        if (this == &other) {
            return;
        }
        name             = std::move(other.name);
        frameRate        = other.frameRate;
        sourceFrameCount = other.sourceFrameCount;
        tracks           = std::move(other.tracks);
        curves           = std::move(other.curves);
        events           = std::move(other.events);
        compressed       = std::move(other.compressed);
    }

    AnimationStatus AnimationClip::Validate() const
    {
        if (!std::isfinite(frameRate) || frameRate < 0.f) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "clip frameRate must be finite and non-negative");
        }
        if (tracks.size() > ANIM_MAX_BONE) {
            return AnimationStatus::Error(AnimationError::InvalidChannel, "clip bone track count exceeds 256");
        }
        std::unordered_set<Name> seenBones;
        seenBones.reserve(tracks.size());
        uint32_t requiredFrames = 0;
        for (const auto &t : tracks) {
            if (const auto s = t.Validate(); !s) {
                return s;
            }
            if (!seenBones.insert(t.boneName).second) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "duplicate bone track: " + std::string(t.boneName.GetStr()));
            }
            if (!t.position.Empty() || !t.scale.Empty() || !t.rotation.Empty()) {
                requiredFrames = std::max(requiredFrames, static_cast<uint32_t>(t.GetLastKeyTime()) + 1u);
            }
        }
        std::unordered_set<Name> seenCurves;
        for (const auto &c : curves) {
            if (const auto s = c.Validate(); !s) {
                return s;
            }
            if (!seenCurves.insert(c.curveName).second) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "duplicate float curve: " + std::string(c.curveName.GetStr()));
            }
            if (!c.keys.Empty()) {
                requiredFrames = std::max(requiredFrames, static_cast<uint32_t>(c.keys.LastKeyTime()) + 1u);
            }
        }
        if (sourceFrameCount > 0 && sourceFrameCount < requiredFrames) {
            return AnimationStatus::Error(AnimationError::InvalidDuration, "explicit clip sourceFrameCount ends before final key");
        }
        for (const auto &e : events) {
            if (e.name.GetStr().empty() || !std::isfinite(e.time) || e.time < 0.f) {
                return AnimationStatus::Error(AnimationError::InvalidChannel, "invalid event marker in clip");
            }
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationClip::Validate(const Skeleton &skeleton) const
    {
        if (const auto s = Validate(); !s) {
            return s;
        }
        for (const auto &t : tracks) {
            if (skeleton.FindBoneIndex(t.boneName) == INVALID_BONE_ID) {
                return AnimationStatus::Error(AnimationError::InvalidChannel,
                                              "clip references unknown skeleton bone: " + std::string(t.boneName.GetStr()));
            }
        }
        if (compressed.IsValid() && compressed.GetNumBones() != skeleton.GetNumBones()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "compressed ACL clip bone count does not match skeleton");
        }
        if (compressed.IsValid() && compressed.GetSkeletonLayout() != 0 &&
            compressed.GetSkeletonLayout() != skeleton.GetLayoutSignature()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "compressed ACL clip skeleton layout signature mismatch");
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationClip::BindToSkeleton(const Skeleton &skeleton, BoundClipLayout &outLayout) const
    {
        if (const auto s = Validate(skeleton); !s) {
            return s;
        }
        outLayout.skeletonLayout = skeleton.GetLayoutSignature();
        outLayout.trackBones.clear();
        outLayout.trackBones.reserve(tracks.size());
        for (const auto &t : tracks) {
            outLayout.trackBones.push_back(skeleton.FindBoneIndex(t.boneName));
        }
        outLayout.useAcl = compressed.IsValid();
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationClip::SampleBound(const Skeleton          &skeleton,
                                               const BoundClipLayout   &layout,
                                               float                    timeSeconds,
                                               std::span<Transform>     outTransforms,
                                               const AnimationBoneMask *boneMask,
                                               AclDecompressionScratch *scratch) const
    {
        if (!skeleton.GetRefPos() || outTransforms.size() != skeleton.GetNumBones()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "destination pose buffer does not match skeleton bone count");
        }
        if (layout.skeletonLayout != skeleton.GetLayoutSignature()) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "bound clip layout does not match skeleton");
        }

        // Restore reference pose for unmasked bones so partial clips never leak stale values while masked-out bones stay untouched.
        const auto &refTransforms = skeleton.GetRefPos()->transforms;
        if (boneMask == nullptr) {
            std::copy(refTransforms.begin(), refTransforms.end(), outTransforms.begin());
        } else {
            for (size_t b = 0; b < refTransforms.size(); ++b) {
                if (boneMask->CheckBit(static_cast<uint32_t>(b))) {
                    outTransforms[b] = refTransforms[b];
                }
            }
        }

        if (layout.useAcl && compressed.IsValid()) {
            if (compressed.Sample(timeSeconds, outTransforms, boneMask, scratch)) {
                return AnimationStatus::Ok();
            }
            if (tracks.empty()) {
                return AnimationStatus::Error(AnimationError::InvalidAsset, "ACL clip decompression failed");
            }
        }

        const AnimFrameTime ft = animation::ConvertTimeToFrame(timeSeconds, frameRate);
        for (size_t i = 0; i < tracks.size() && i < layout.trackBones.size(); ++i) {
            const BoneIndex boneIdx = layout.trackBones[i];
            if (boneIdx >= outTransforms.size()) {
                continue;
            }
            if (boneMask != nullptr && !boneMask->CheckBit(boneIdx)) {
                continue;
            }
            outTransforms[boneIdx] = tracks[i].SampleAt(ft, refTransforms[boneIdx]);
        }
        return AnimationStatus::Ok();
    }

    AnimationStatus AnimationClip::SamplePose(AnimPose &pose, float timeSeconds, AclDecompressionScratch *scratch) const
    {
        if (pose.skeleton == nullptr) {
            return AnimationStatus::Error(AnimationError::InvalidSkeleton, "pose has no skeleton");
        }
        BoundClipLayout layout;
        if (const auto s = BindToSkeleton(*pose.skeleton, layout); !s) {
            return s;
        }
        pose.transforms.resize(pose.skeleton->GetNumBones());
        return SampleBound(*pose.skeleton, layout, timeSeconds, pose.transforms, &pose.boneMask, scratch);
    }

    Transform AnimationClip::ExtractRootDelta(const Skeleton &skeleton,
                                              BoneIndex       rootBone,
                                              float           prevTime,
                                              float           currTime,
                                              bool            loopedWrap) const noexcept
    {
        if (rootBone >= skeleton.GetNumBones() || !skeleton.GetRefPos()) {
            return Transform::GetIdentity();
        }
        const auto      *bone   = skeleton.GetBoneByIndex(rootBone);
        const auto      *track  = bone ? FindTrack(bone->name) : nullptr;
        const bool       useAcl = (track == nullptr) && compressed.IsValid() && compressed.GetNumBones() == skeleton.GetNumBones() &&
                                  skeleton.GetNumBones() <= ANIM_MAX_BONE && rootBone < ANIM_MAX_BONE;
        if (track == nullptr && !useAcl) {
            return Transform::GetIdentity();
        }
        const Transform &ref = skeleton.GetRefPos()->transforms[rootBone];
        auto sampleAt = [&](float t) -> Transform {
            if (track != nullptr) {
                return track->SampleAt(animation::ConvertTimeToFrame(t, frameRate), ref);
            }
            std::array<Transform, ANIM_MAX_BONE> pose{};
            pose[rootBone] = ref;
            AnimationBoneMask mask;
            mask.SetBit(rootBone);
            if (compressed.Sample(t, std::span<Transform>(pose.data(), skeleton.GetNumBones()), &mask, nullptr)) {
                return pose[rootBone];
            }
            return ref;
        };
        auto deltaBetween = [](const Transform &from, const Transform &to) -> Transform {
            Transform d;
            d.translation = to.translation - from.translation;
            d.scale       = VEC3_ONE;
            Quaternion invFrom = from.rotation;
            invFrom.Normalize();
            d.rotation = invFrom.Conjugate() * to.rotation;
            d.rotation.Normalize();
            return d;
        };

        if (!loopedWrap) {
            return deltaBetween(sampleAt(prevTime), sampleAt(currTime));
        }
        const float     dur = GetDuration();
        const Transform d1  = deltaBetween(sampleAt(prevTime), sampleAt(dur));
        const Transform d2  = deltaBetween(sampleAt(0.f), sampleAt(currTime));
        Transform       combined;
        combined.translation = d1.translation + d2.translation;
        combined.scale       = VEC3_ONE;
        combined.rotation    = d1.rotation * d2.rotation;
        combined.rotation.Normalize();
        return combined;
    }

} // namespace sky
