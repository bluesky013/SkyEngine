#pragma once

#include <animation/core/AnimationClip.h>
#include <animation/core/AnimationStatus.h>
#include <core/util/Uuid.h>
#include <framework/asset/Asset.h>
#include <framework/serialization/BinaryArchive.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sky::animation {

    enum class ClipTrackEncoding : uint8_t {
        Raw = 0,
        Acl,
        END
    };

    constexpr bool IsValidClipTrackEncoding(uint32_t raw) noexcept
    {
        return raw < static_cast<uint32_t>(ClipTrackEncoding::END);
    }

    struct AnimBulkSlice {
        uint32_t offset = 0;
        uint32_t size   = 0;
    };

    struct AnimChannelHeader {
        std::string       name;
        AnimInterpolation posInterp   = AnimInterpolation::Linear;
        AnimInterpolation scaleInterp = AnimInterpolation::Linear;
        AnimInterpolation rotInterp   = AnimInterpolation::Linear;
        AnimBulkSlice     posTimes;
        AnimBulkSlice     posValues;
        AnimBulkSlice     scaleTimes;
        AnimBulkSlice     scaleValues;
        AnimBulkSlice     rotTimes;
        AnimBulkSlice     rotValues;
    };

    struct AnimCurveHeader {
        std::string       name;
        AnimInterpolation interp = AnimInterpolation::Linear;
        AnimBulkSlice     times;
        AnimBulkSlice     values;
    };

    struct AnimEventHeader {
        float       time = 0.f;
        std::string name;
        std::string payloadJson;
    };

    struct AnimAclBuildHint {
        bool    enabled          = true;
        float   errorThreshold   = 0.005f;
        uint8_t compressionLevel = 2;
    };

    struct AnimationClipAssetData {
        static constexpr uint32_t CURRENT_VERSION = 4;

        uint32_t                      version          = CURRENT_VERSION;
        std::string                   name;
        float                         frameRate        = 30.f;
        Uuid                          skeleton;
        uint32_t                      sourceFrameCount = 0;
        ClipTrackEncoding             encoding         = ClipTrackEncoding::Raw;
        uint64_t                      aclSkeletonLayout = 0;
        uint32_t                      aclNumBones       = 0;
        uint32_t                      aclNumSamples     = 0;
        AnimBulkSlice                 aclBlob;
        std::vector<AnimChannelHeader> channels;
        std::vector<AnimCurveHeader>   curves;
        std::vector<AnimEventHeader>   events;

        // Transient authoring/build scratch (never serialized by Save()).
        std::vector<AnimBoneTrack>            sourceTracks;
        std::vector<AnimFloatCurveTrack>      sourceCurves;
        std::vector<AnimEventMarker>          sourceEvents;
        std::vector<uint8_t>                  sourceAclBlob;
        AnimAclBuildHint                      aclHint;
        AnimationStatus                       validation;

        bool IsLoadValid() const noexcept
        {
            return static_cast<bool>(validation);
        }

        void Save(BinaryOutputArchive &ar) const;
        void Load(BinaryInputArchive &ar);

        // Populate transient build scratch from an in-memory AnimationClip.
        AnimationStatus PopulateFromClip(const AnimationClip &clip, const Uuid &skeletonUuid, const AnimAclBuildHint &hint = {});

        // Pack transient tracks/curves/events + optional ACL blob into contiguous bulk bytes and populate headers.
        AnimationStatus BuildBulk(std::vector<uint8_t> &outBulk);

        void clear();
    };

    // Human- and AI-readable `.anim` JSON source codec.
    AnimationStatus ParseAnimJsonSource(std::string_view jsonText,
                                        AnimationClip   &outClip,
                                        Uuid            &outSkeletonUuid,
                                        AnimAclBuildHint &outAclHint);

    AnimationStatus WriteAnimJsonSource(const AnimationClip    &clip,
                                        const Uuid             &skeletonUuid,
                                        const AnimAclBuildHint &aclHint,
                                        std::string            &outJson);

    // Build or reuse the cached immutable AnimationClip on Asset<AnimationClip>.
    AnimClipPtr FetchOrCreateAnimationClipByAsset(const std::shared_ptr<Asset<AnimationClip>> &asset, AnimationStatus *status = nullptr);

} // namespace sky::animation

namespace sky {

    template <>
    struct AssetTraits<sky::AnimationClip> {
        using DataType                                   = sky::animation::AnimationClipAssetData;
        static constexpr std::string_view ASSET_TYPE     = "AnimationClip";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
    };

} // namespace sky
