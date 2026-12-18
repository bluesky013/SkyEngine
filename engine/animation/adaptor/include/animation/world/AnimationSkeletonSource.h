#pragma once

#include <animation/IAnimationSkeletonSource.h>
#include <aurora/renderer/ISkeletalRigSource.h>

#include <memory>

namespace sky::animation {

    aurora::SkinStatus                          BuildSkinTargetLayout(const Skeleton &skeleton, aurora::SkinTargetLayout &out);
    std::unique_ptr<IAnimationSkeletonSource>   CreateAnimationSkeletonSource();
    std::unique_ptr<aurora::ISkeletalRigSource> CreateSkeletalRigSource();

} // namespace sky::animation
