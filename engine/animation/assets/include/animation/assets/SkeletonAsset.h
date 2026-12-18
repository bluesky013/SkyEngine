#pragma once

#include <animation/core/Skeleton.h>
#include <core/math/Transform.h>
#include <framework/asset/Asset.h>
#include <framework/serialization/BinaryArchive.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace sky::animation {

    struct SkeletonAssetData : public SkeletonData {
        static constexpr uint32_t CURRENT_VERSION = 2;
        static constexpr uint32_t LEGACY_VERSION  = 1;

        uint32_t        version = CURRENT_VERSION;
        AnimationStatus validation;

        bool IsLoadValid() const noexcept
        {
            return static_cast<bool>(validation);
        }

        void Save(BinaryOutputArchive &ar) const;
        void Load(BinaryInputArchive &ar);
        void clear();
    };

    // JSON source codec for `.skeleton` (bones, refPos, sockets, humanoidMap).
    AnimationStatus ParseSkeletonSource(std::string_view jsonText, SkeletonData &outData);
    AnimationStatus WriteSkeletonSource(const SkeletonData &data, std::string &outJson);

    // Build or reuse the immutable runtime Skeleton cached on Asset<Skeleton>.
    SkeletonPtr FetchOrCreateSkeletonByAsset(const std::shared_ptr<Asset<Skeleton>> &asset, AnimationStatus *status = nullptr);

} // namespace sky::animation

// Specialization must precede any use of Asset<sky::Skeleton>.
namespace sky {

    template <>
    struct AssetTraits<sky::Skeleton> {
        using DataType                                   = sky::animation::SkeletonAssetData;
        static constexpr std::string_view ASSET_TYPE     = "AuroraSkeleton";
        static constexpr SerializeType    SERIALIZE_TYPE = SerializeType::BIN;
    };

} // namespace sky
