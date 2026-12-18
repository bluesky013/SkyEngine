#pragma once

#include <animation/IAnimationSkeletonSource.h>

#include <memory>

namespace sky::animation {

    std::unique_ptr<IAnimationSkeletonSource> CreateAnimationSkeletonSource();

} // namespace sky::animation
